// AgentDock-Owned-Resource: dsh-runtime-merge/v1
import { createRequire } from 'node:module';
import { pathToFileURL } from 'node:url';
import { readFileSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';

/**
 * 在原生 dsh Node 入口运行前，使用其公开加载器合并个人层与当前 MCP 层。
 * Args: process.argv: 原生入口和应用生成的 --config；环境由原生 launcher 建立。
 * Returns: 更新本进程参数；合并失败保留原生个人配置并禁用本次 MCP 接入。
 * Raises: 无；不记录用户配置、路径、凭据或异常正文。
 */
async function prepare() {
  // 仅移除本应用的预加载项，避免向工具子进程传播；保留用户原有 Node 选项。
  if (process.env.NODE_OPTIONS) process.env.NODE_OPTIONS = process.env.NODE_OPTIONS.replace('--import=' + import.meta.url, '').trim();
  const index = process.argv.indexOf('--config');
  if (index < 0 || !process.argv[index + 1]) return;
  try {
    const source = process.argv[index + 1];
    const own = JSON.parse(readFileSync(source, 'utf8'));
    if (!Array.isArray(own) || own.length < 1 || own.length > 2 || own.some(patch => !Array.isArray(patch.insert) || patch.insert.length !== 1 || !['agent-dock-memory', 'agent-dock-dsh-source'].includes(patch.insert[0].id))) throw new Error();
    const require = createRequire(pathToFileURL(process.argv[1]));
    const boot = await import(pathToFileURL(require.resolve('@deepseek-ai/dsh-app-boot')).href);
    const include = await import(pathToFileURL(require.resolve('@cordisjs/plugin-include')).href);
    const yaml = require('js-yaml');
    const personal = boot.loadPersonalPatches('dsh') ?? [];
    const merged = join(dirname(source), 'merged-mcp.yaml');
    // 使用客户端同一 schema 保留 !!js 表达式，避免展开环境密钥。
    writeFileSync(merged, yaml.dump([...personal, ...own], { schema: include.entryListSchema, noRefs: true }), { mode: 0o600 });
    process.argv[index + 1] = merged;
  } catch {
    process.argv.splice(index, 2);
    process.stderr.write('Agent Dock: memory extension unavailable; native personal configuration retained.\n');
  }
}
if (process.argv[2] === '--agent-dock-prepare') {
  try {
    let input=''; for await (const chunk of process.stdin) {input+=chunk;if(Buffer.byteLength(input)>1048576)throw Error();}
    const require=createRequire(pathToFileURL(process.argv[3]));
    const boot=await import(pathToFileURL(require.resolve('@deepseek-ai/dsh-app-boot')).href);
    const include=await import(pathToFileURL(require.resolve('@cordisjs/plugin-include')).href);
    const yaml=require('js-yaml');
    const output=yaml.dump([...(boot.loadPersonalPatches('dsh')??[]),...JSON.parse(input)],{schema:include.entryListSchema,noRefs:true});
    if(Buffer.byteLength(output)>1048576)throw Error();
    process.stdout.write(output);
  } catch { process.stderr.write('Agent Dock: configuration preparation failed.\n');process.exitCode=1; }
} else await prepare();
