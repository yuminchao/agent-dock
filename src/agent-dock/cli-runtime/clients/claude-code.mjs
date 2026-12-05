import { listSessions as readCatalog } from './claude-catalog.mjs';
import path from 'node:path';
import { stat, readFile } from 'node:fs/promises';
import { runProcess } from '../common/process.mjs';
const failure = code => Object.assign(new Error(code), { code });
const exists = async file => { try { return (await stat(file)).isFile(); } catch { return false; } };

/** 解析绝对入口或 PATH 中的官方原生入口。
 * Args:
 *   configuredPath: 用户配置路径。
 *   env: 独立的路径搜索环境。
 * Returns: 原生可执行文件绝对路径。
 * Raises: ClientNotFound 或 UnsupportedClientEntry。
 */
async function resolveEntry(configuredPath, env, readShim) {
  let entry = configuredPath;
  if (!entry) {
    const key = Object.keys(env).find(key => key.toLowerCase() === 'path');
    const dirs = (env[key] ?? '').split(path.delimiter).filter(dir => path.isAbsolute(dir));
    for (const dir of dirs) {
      for (const name of ['claude.exe', 'claude.cmd', 'claude.bat']) {
        const candidate = path.join(dir, name);
        if (await exists(candidate)) { entry = candidate; break; }
      }
      if (entry) break;
    }
  }
  if (!entry || !path.isAbsolute(entry) || !await exists(entry)) throw failure('ClientNotFound');
  if (/\.exe$/i.test(entry)) return entry;
  if (!/\.(cmd|bat)$/i.test(entry)) throw failure('UnsupportedClientEntry');
  let template;
  try {
    if ((await stat(entry)).size > 65536) throw failure('UnsupportedClientEntry');
    template = (await readShim(entry, 'utf8')).replaceAll('\\', '/');
  } catch { throw failure('UnsupportedClientEntry'); }
  if (!template.includes('@anthropic-ai/claude-code/bin/claude.exe')) throw failure('UnsupportedClientEntry');
  const candidate = path.join(path.dirname(entry), 'node_modules', '@anthropic-ai', 'claude-code', 'bin', 'claude.exe');
  if (await exists(candidate)) return candidate;
  throw failure('UnsupportedClientEntry');
}

/** 只读探测 Claude 版本与帮助能力，共享五秒执行期限。
 * Args:
 *   request: 客户端配置、工作目录与取消信号。
 *   runtime: 可注入环境及无 shell 进程执行器。
 * Returns: 配置路径、解析路径、版本和有证据的能力。
 * Raises: ClientNotFound、UnsupportedClientEntry、UnsupportedVersion、ProbeFailed 或 Timeout。
 */
export async function probe(request, runtime = {}) {
  if ((request.signal ?? runtime.signal)?.aborted) throw failure('Cancelled');
  const deadline = performance.now() + 5000;
  const env = runtime.env ?? process.env;
  const configuredPath = request.client.configuredPath;
  const resolvedExecutable = await resolveEntry(configuredPath, env, runtime.readFile ?? readFile);
  const execute = runtime.runProcess ?? runProcess;
  async function command(args) {
    const timeoutMs = Math.floor(deadline - performance.now());
    if (timeoutMs <= 0) throw failure('Timeout');
    try {
      const result = await execute(resolvedExecutable, args, { timeoutMs, cwd: request.cwd, signal: request.signal ?? runtime.signal, env });
      if (performance.now() >= deadline) throw failure('Timeout');
      if (result.code !== 0) throw failure('ProbeFailed');
      return result.stdout ?? '';
    } catch (error) { throw failure(['Timeout', 'Cancelled'].includes(error.code) ? error.code : 'ProbeFailed'); }
  }
  const versionText = await command(['--version']);
  const version = versionText.match(/^(\d+\.\d+\.\d+) \(Claude Code\)/)?.[1];
  if (!version) throw failure('UnsupportedVersion');
  const help = await command(['--help']);
  const known = version === '2.1.283';

  return { configuredPath, resolvedExecutable, version, capabilities: {
    listSessions: known, newSession: known && /--session-id\b/.test(help),
    resumeExact: known && /--resume\b/.test(help),
    identityEvents: false, titleEvents: false, gracefulExit: false,
  } };
}





/** 探测版本后读取只读目录。
 * Args: request 标准请求；runtime 测试环境。
 * Returns: 绑定已验证版本的目录页。
 * Raises: 探测或读取错误。
 */
export async function listSessions(request, runtime = {}) {
  const verified = await (runtime.probe ?? probe)(request, runtime);
  return readCatalog(request, { ...runtime, verifiedVersion: verified.version });
}

export { prepare, installationPlan, cleanupPlan } from './claude-launch.mjs';
