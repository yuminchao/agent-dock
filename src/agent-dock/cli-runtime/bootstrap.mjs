import * as fs from 'node:fs/promises';
import { lstatSync, readFileSync } from 'node:fs';
import path from 'node:path';
import { spawn } from 'node:child_process';
import os from 'node:os';
import { pathToFileURL, fileURLToPath } from 'node:url';
import { createBootstrapPlan, consumeBootstrapPlan, cleanupBootstrapPlan } from './common/bootstrap-resources.mjs';
import { directory, readFile } from './common/resources.mjs';
import { parseJson } from './protocol.mjs';
import { runProcess } from './common/process.mjs';
import { logger, initializeLogging } from './common/logging.mjs';
import { parseConfig } from '../adapters/opencode/capture-core.mjs';
import { installationPlan as codex } from './clients/codex-launch.mjs';
import { installationPlan as claude } from './clients/claude-launch.mjs';
import { installationPlan as opencode } from './clients/opencode-launch.mjs';
import { installationPlan as dsh } from './clients/dsh-launch.mjs';
import { installationPlan as antigravity } from './clients/antigravity.mjs';
const policies = { antigravity, codex, 'claude-code': claude, opencode, dsh };
const fail = code => Object.assign(new Error(code), { code });

/** 归一可信资源路径；Windows 文件 URI 与本地路径使用同一不区分大小写身份。
 * Args: value 为配置路径；windows 表示发行根使用 Windows 路径。Returns: 规范绝对路径或空。Raises: 无。
 */
function resourceIdentity(value, windows) {
  if(typeof value !== 'string')return undefined;
  try {
    if(/^file:/i.test(value))value=fileURLToPath(new URL(value));
    if(windows && /^\/[a-z]:\//i.test(value))value=value.slice(1);
    const paths=windows?path.win32:path.posix;
    if(!paths.isAbsolute(value))return undefined;
    const normalized=paths.normalize(value).replace(/[\\/]+$/,'');
    return windows?normalized.toLowerCase():normalized;
  } catch {return undefined;}
}

/** 只读验证旧发行位置的自有模块；不执行候选文件。
 * Args: candidate 为规范文件路径，root 为可信当前发行根，paths 为平台路径工具。
 * Returns: 布局与标记匹配，或与可信模块正文一致时为真。Raises: 无。
 */
function verifiedPreviousResource(candidate, root, paths) {
  if(!candidate)return false;
  const kinds=[['adapters/opencode/plugin.mjs','// AgentDock-Owned-Resource: opencode-source/v1'],['adapters/dsh/runtime-merge.mjs','// AgentDock-Owned-Resource: dsh-runtime-merge/v1']];
  const relative=kinds.find(([file])=>candidate.replaceAll('\\','/').toLowerCase().endsWith(`/${file}`));
  if(!relative)return false;
  const read=file=>{const stat=lstatSync(file);if(!stat.isFile() || stat.isSymbolicLink() || stat.size>1048576)throw new Error();return readFileSync(file,'utf8').replace(/^\uFEFF/,'').replaceAll('\r\n','\n');};
  try {
    const [file,marker]=relative,content=read(candidate);
    if(content.startsWith(`${marker}\n`))return true;
    const trusted=read(paths.join(root,file));
    return content.trimEnd()===trusted.replace(new RegExp(`^${marker}\n`),'').trimEnd();
  } catch {return false;}
}

/** 复制维护环境；仅按可信发行资源与保留配置名称剥离自有业务连接。
 * Args: parent 为继承环境；applicationRoot 为可信发行根，默认来自模块位置。
 * Returns: 独立环境，保留用户第三方插件与其它选项。Raises: InvalidConfig。
 */
export function maintenanceEnvironment(parent, applicationRoot = fileURLToPath(new URL('../',import.meta.url))) {
  const windows=process.platform==='win32' || /^[a-z]:[\\/]|^\\\\/i.test(applicationRoot);
  const paths=windows?path.win32:path.posix;
  const identity=value=>resourceIdentity(value,windows);
  const resources=new Set(['adapters/opencode/plugin.mjs','adapters/dsh/runtime-merge.mjs'].map(file=>identity(paths.join(applicationRoot,file))));
  resources.delete(undefined);
  const moduleDirectories=new Set(['adapters','adapters/opencode','adapters/dsh'].map(file=>identity(paths.join(applicationRoot,file))));
  moduleDirectories.delete(undefined);
  const owned=value=>{const id=identity(value);return resources.has(id) || verifiedPreviousResource(id,applicationRoot,paths);};
  const ownedDirectory=value=>{
    const id=identity(value);if(!id)return false;
    if(moduleDirectories.has(id))return true;
    const normalized=id.replaceAll('\\','/').toLowerCase();
    if(normalized.endsWith('/adapters'))return owned(paths.join(id,'opencode/plugin.mjs')) || owned(paths.join(id,'dsh/runtime-merge.mjs'));
    if(normalized.endsWith('/adapters/opencode'))return owned(paths.join(id,'plugin.mjs'));
    if(normalized.endsWith('/adapters/dsh'))return owned(paths.join(id,'runtime-merge.mjs'));
    return false;
  };
  const env={...parent};
  for(const key of Object.keys(env)) {
    if(/^AGENT_DOCK_/i.test(key)){delete env[key];continue;}
    if(/^NODE_OPTIONS$/i.test(key)) {
      const tokens=env[key].match(/(?:[^\s"']+|"[^"]*"|'[^']*')+/g) ?? [];
      const kept=[];
      for(let index=0;index<tokens.length;index++) {
        const token=tokens[index];
        const assignment=token.match(/^(--require|--import|-r)=(.*)$/);
        const unquote=value=>value.replace(/["']/g,'');
        if(assignment && owned(unquote(assignment[2])))continue;
        if(['--require','--import','-r'].includes(token) && index+1<tokens.length && owned(unquote(tokens[index+1]))) {index++;continue;}
        kept.push(token);
      }
      if(kept.length)env[key]=kept.join(' ');else delete env[key];
    } else if(/^NODE_PATH$/i.test(key)) {
      env[key]=env[key].split(windows?';':':').filter(value=>!ownedDirectory(value)).join(windows?';':':');
      if(!env[key])delete env[key];
    } else if(/^OPENCODE_CONFIG_CONTENT$/i.test(key)) {
      let config;
      try {config=parseConfig(env[key]);}catch {throw fail('InvalidConfig');}
      if(!config || typeof config!=='object' || Array.isArray(config))throw fail('InvalidConfig');
      if(Array.isArray(config.plugin))config.plugin=config.plugin.filter(value=>!owned(value));
      if(config.mcp && typeof config.mcp==='object' && !Array.isArray(config.mcp))delete config.mcp.agent_dock_memory;
      env[key]=JSON.stringify(config);
    }
  }
  return env;
}
/** 执行产品固定策略；依赖只能由可信宿主解析，不能由 wire 注入命令。
 * Args: request 为 kind/hash；options 为宿主解析的 Node/npm/user prefix、取消与原始输出接收器。
 * Returns: 手工操作状态或待复检入口；不表示能力已通过。
 * Raises: 策略、发行资源、安装、取消或期限错误。
 */
export async function executeInstallation(request, { node, npm, prefix, signal, timeoutMs = 300000, output = () => {}, errorOutput = output, env = process.env } = {}) {
  const policy = Object.hasOwn(policies, request.kind) ? policies[request.kind]() : undefined;
  if (!policy || request.installationPlanId !== policy.launchPlanId || Object.keys(request).some(key => !['kind', 'installationPlanId'].includes(key))) throw fail('PolicyMismatch');
  if (policy.strategy.steps[0].tool === 'manual') return { manual: true };
  if (!node || !(await fs.stat(node).catch(() => null))?.isFile()) throw fail('RuntimeResourceMissing');
  if (!npm || !path.isAbsolute(npm) || !/[/\\]node_modules[/\\]npm[/\\]bin[/\\]npm-cli\.js$/i.test(npm) || !(await fs.stat(npm).catch(() => null))?.isFile()) throw fail('NpmUnavailable');
  if (!prefix || !path.isAbsolute(prefix)) throw fail('InvalidUserPrefix');
  await fs.mkdir(prefix, { recursive: true });
  if (signal?.aborted) throw fail('Cancelled');
  const argv = [...policy.strategy.steps[0].argv, '--prefix', prefix];
  await new Promise((resolve, reject) => {
    const child = spawn(node, [npm, ...argv], { shell: false, windowsHide: true, cwd: prefix, env: maintenanceEnvironment(env), stdio: ['ignore', 'pipe', 'pipe'] });
    let failure;
    const stop = code => {
      if (failure) return;
      failure = fail(code);
      if (process.platform === 'win32' && child.pid) {
        const killer = spawn(path.join(process.env.SystemRoot, 'System32/taskkill.exe'), ['/PID', String(child.pid), '/T', '/F'], { shell:false, windowsHide:true, stdio:'ignore' });
        killer.on('error', () => child.kill());
      } else child.kill('SIGKILL');
    };
    const abort = () => stop('Cancelled');
    signal?.addEventListener('abort', abort, { once:true });
    const timer = setTimeout(() => stop('Timeout'), timeoutMs);
    child.stdout.on('data', output);
    child.stderr.on('data', errorOutput);
    child.on('error', () => { failure ??= fail('InstallerFailed'); });
    child.on('close', code => {
      clearTimeout(timer); signal?.removeEventListener('abort', abort);
      if (failure) reject(failure); else if (code !== 0) reject(fail('InstallerFailed')); else resolve();
    });
  });
  const names = { codex:'codex', 'claude-code':'claude', opencode:'opencode' };
  return { configuredPath:path.join(prefix, process.platform === 'win32' ? `${names[request.kind]}.cmd` : `bin/${names[request.kind]}`) };
}

/** 执行独立维护协议；标准输出仅传输终端文本，归属结果写入私有文件。
 * Args: input 为宿主固定请求；runtime 为随包 Node 所在目录。
 * Returns: 无。Raises: 协议、资源或文件错误。
 */
export async function runBootstrap(input, runtime = path.dirname(process.execPath)) {
  initializeLogging();
  if (!input || Object.keys(input).some(k => !['operation','root','owner','installationPlanId','execution'].includes(k)) || !['prepare','probe','plan','install','cleanup'].includes(input.operation)) throw fail('InvalidBootstrapRequest');
  if(input.execution && (Object.keys(input.execution).sort().join(',') !== 'configuredPath,operation' || !['probe','plan','install'].includes(input.execution.operation) || typeof input.execution.configuredPath !== 'string' || input.execution.configuredPath.includes('\0')))throw fail('InvalidBootstrapRequest');
  const policy=Object.hasOwn(policies,input.owner?.kind)?policies[input.owner.kind]():undefined;
  const request = {root:input.root,owner:input.owner,installationPlanId:input.installationPlanId ?? policy?.launchPlanId,...(input.execution?{execution:input.execution}:{})};
  if(input.operation === 'prepare') {
    if(!policy || request.installationPlanId!==policy.launchPlanId)throw fail('PolicyMismatch');
    await createBootstrapPlan(request);
    if(input.execution) await fs.writeFile(path.join(await directory(request.root),'bootstrap-request.json'),JSON.stringify({...request,operation:input.execution.operation}),{flag:'wx',mode:0o600});
    return;
  }
  if(input.operation === 'cleanup') { await cleanupBootstrapPlan(request); return; }
  const plan = await consumeBootstrapPlan(request);
  if(plan.execution && plan.execution.operation !== input.operation)throw fail('BootstrapResourceInvalid');
  let result;
  try {
    if(input.operation === 'plan') {
      if(!policy || policy.launchPlanId!==plan.installationPlanId)throw fail('PolicyMismatch');
      result={owner:plan.owner,installationPlanId:plan.installationPlanId,ok:true,strategy:policy.strategy};
    } else if(input.operation === 'probe') {
      if(!plan.execution)throw fail('InvalidBootstrapRequest');
      const modules = {codex:'codex','claude-code':'claude-code',opencode:'opencode',dsh:'dsh',antigravity:'antigravity'};
      if(!Object.hasOwn(modules,plan.owner.kind))throw fail('UnsupportedClient');
      const client=await import(`./clients/${modules[plan.owner.kind]}.mjs`);
      const env=maintenanceEnvironment(process.env);
      // 适配器的进程工具会合并父环境，显式 undefined 防止被移除键重新继承。
      for(const key of Object.keys(process.env))if(!Object.hasOwn(env,key))env[key]=undefined;
      const probe=await client.probe({client:{kind:plan.owner.kind,configuredPath:plan.execution.configuredPath}},{env,runProcess:async(executable,argv,options)=>{
        const reply=await runProcess(executable,argv,{...options,env});
        process.stdout.write(reply.stdout);process.stderr.write(reply.stderr);
        return reply;
      }});
      result={owner:plan.owner,installationPlanId:plan.installationPlanId,ok:true,probe};
    } else {
    // 安装目录固定在当前用户下；不接受 wire 路径和 shell 命令。
    const installed = await executeInstallation({kind:plan.owner.kind,installationPlanId:plan.installationPlanId},{
      node:process.execPath, npm:await resolveNpm(runtime), prefix:path.join(os.homedir(),'.agent-dock','cli'),
      output:chunk=>process.stdout.write(chunk), errorOutput:chunk=>process.stderr.write(chunk)
    });
    result = {owner:plan.owner,installationPlanId:plan.installationPlanId,ok:true,...installed};
    }
  } catch(error) { result = {owner:plan.owner,installationPlanId:plan.installationPlanId,ok:false,error:{code:error.code ?? 'InstallerFailed'}}; }
  const root = await directory(request.root);
  await fs.writeFile(path.join(root,'bootstrap-result.tmp'),JSON.stringify(result),{flag:'wx',mode:0o600});
  await fs.rename(path.join(root,'bootstrap-result.tmp'),path.join(root,'bootstrap-result.json'));
  logger[result.ok?'debug':'warn']('bootstrap_complete',{operation:input.operation,clientKind:plan.owner.kind,ok:result.ok,code:result.error?.code});
}

/** 解析标准 npm-cli.js 入口，不执行 npm.cmd。Args: runtime 为随包 Node 目录。Returns: 普通脚本路径或空。Raises: 无。
 */
async function resolveNpm(runtime) {
  const pathKey=Object.keys(process.env).find(key=>key.toLowerCase()==='path');
  for(const dir of [runtime,...(process.env[pathKey] ?? '').split(path.delimiter)]) {
    if(!path.isAbsolute(dir))continue;
    const candidate=path.join(dir,'node_modules/npm/bin/npm-cli.js');
    const stat=await fs.lstat(candidate).catch(()=>null);
    if(stat?.isFile() && !stat.isSymbolicLink())return candidate;
  }
}

if(process.argv[1] && pathToFileURL(path.resolve(process.argv[1])).href === import.meta.url) {
  try {
    let input='';
    if(process.argv.length===4 && process.argv[2]==='--request-file') {
      const file=path.resolve(process.argv[3]);
      if(path.basename(file)!=='bootstrap-request.json')throw fail('InvalidBootstrapRequest');
      input=await readFile(await directory(path.dirname(file)),'bootstrap-request.json');
    } else {
      if(process.argv.length!==2)throw fail('InvalidBootstrapRequest');
      for await(const chunk of process.stdin) { input+=chunk; if(Buffer.byteLength(input)>65536)throw fail('InputLimitExceeded'); }
    }
    const parsed=parseJson(input); if(!parsed.ok)throw fail('InvalidBootstrapRequest');
    await runBootstrap(parsed.value);
  } catch(error) { logger.error('bootstrap_failed',{code:'BootstrapFailed'});process.stderr.write(`${error.code ?? 'BootstrapFailed'}\n`); process.exitCode=1; }
}
