import path from 'node:path';
import { stat, readFile } from 'node:fs/promises';
import { runProcess } from '../common/process.mjs';
import { listSessions as readCatalog } from './codex-catalog.mjs';
import { logger } from '../common/logging.mjs';
export { connectCodexAppServer } from './codex-app-server.mjs';
export { openCodexChat } from './codex-chat.mjs';

/** 探测已验证入口后只读列出本机目录。
 * Args: request 为标准请求；runtime 提供可测试探测器与读取环境。
 * Returns: 按实际元数据校验的目录页。
 * Raises: 探测或目录读取错误。
 */
export async function listSessions(request, runtime = {}) {
  await (runtime.probe ?? probe)(request, runtime);
  return readCatalog(request, runtime);
}

const failure = code => Object.assign(new Error(code), { code });
const exists = async file => { try { return (await stat(file)).isFile(); } catch { return false; } };

/** 通过 Codex 原生协议修改已登记会话的名称。
 * Args: request 为固定原生身份与新名称，runtime 提供可注入的进程执行器。
 * Returns: 原生接口确认成功后的空结果。
 * Raises: 身份、名称、能力、进程或服务错误。
 */
export async function renameSession(request, runtime = {}) {
  const name = request.title.trim();
  if (!/^[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}$/i.test(request.nativeId))
    throw failure('InvalidNativeSessionId');
  if (!name || /[\u0000-\u001f\u007f\u2028\u2029]/u.test(name) || name.toLowerCase() === request.nativeId.toLowerCase())
    throw failure('InvalidSessionTitle');
  const { resolvedExecutable } = await (runtime.probe ?? probe)(request, runtime);
  const messages = [
    { id: 1, method: 'initialize', params: { clientInfo: { name: 'agent-dock', version: '1' } } },
    { method: 'initialized' },
    { id: 2, method: 'thread/name/set', params: { threadId: request.nativeId, name } },
  ];
  const readLine = line => { try { return JSON.parse(line); } catch { return null; } };
  const response = await (runtime.runProcess ?? runProcess)(resolvedExecutable, ['app-server', '--listen', 'stdio://'], {
    cwd: request.scope.projectPath, env: runtime.env, signal: request.signal, timeoutMs: 8000,
    input: messages.map(message => JSON.stringify(message)).join('\n') + '\n',
    closeInputOnLine: line => readLine(line)?.id === 2,
  });
  const reply = response.stdout.split('\n').map(readLine).find(message => message?.id === 2);
  if (reply?.error?.code === -32601) throw failure('UnsupportedCapability');
  if (response.code !== 0 || !reply?.result || reply.error) throw failure('SessionRenameFailed');
  return {};
}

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
      for (const name of ['codex.exe', 'codex.cmd', 'codex.bat']) {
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
  if (!template.includes('@openai/codex/bin/codex.js')) throw failure('UnsupportedClientEntry');
  const base = path.join(path.dirname(entry), 'node_modules', '@openai', 'codex');
  const roots = [path.join(base, 'node_modules', '@openai', 'codex-win32-x64'), path.join(path.dirname(entry), 'node_modules', '@openai', 'codex-win32-x64'), base];
  for (const root of roots) {
    for (const layout of ['bin', 'codex']) {
      const candidate = path.join(root, 'vendor', 'x86_64-pc-windows-msvc', layout, 'codex.exe');
      if (await exists(candidate)) return candidate;
    }
  }
  throw failure('UnsupportedClientEntry');
}

/** 只读探测 Codex 版本与帮助能力，共享五秒执行期限。
 * Args:
 *   request: 客户端配置、工作目录与取消信号。
 *   runtime: 可注入环境及无 shell 进程执行器。
 * Returns: 配置路径、解析路径、版本和有证据的能力。
 * Raises: ClientNotFound、UnsupportedClientEntry、ProbeFailed 或 Timeout。
 */
export async function probe(request, runtime = {}) {
  const deadline = performance.now() + 5000;
  const env = runtime.env ?? process.env;
  const configuredPath = request.client.configuredPath;
  const log = runtime.logger ?? logger;
  const fields = { clientKind: 'codex', requestId: request.requestId, operation: request.operation };
  /** 记录探测阶段耗时和结果。Args: phase 固定阶段，action 探测，metadata 结果元信息。Returns: 原探测结果。Raises: 原错误。 */
  async function stage(phase, action, metadata) {
    const started = performance.now();
    const context = { ...fields, phase, timeoutMs: Math.max(0, Math.floor(deadline - started)) };
    log.debug('agent_probe_stage_start', context);
    try {
      const result = await action();
      log.debug('agent_probe_stage_complete', { ...context, ...metadata?.(result), durationMs: Math.round(performance.now() - started), ok: true });
      return result;
    } catch (error) {
      log.warn('agent_probe_stage_complete', { ...context, code: error.code ?? 'ProbeFailed', durationMs: Math.round(performance.now() - started), ok: false });
      throw error;
    }
  }
  const entrySource = configuredPath ? 'configured' : 'path';
  const resolvedExecutable = await stage('resolve-entry', () => resolveEntry(configuredPath, env, runtime.readFile ?? readFile), () => ({entrySource}));
  const execute = runtime.runProcess ?? runProcess;
  async function command(args) {
    const timeoutMs = Math.floor(deadline - performance.now());
    if (timeoutMs <= 0) throw failure('Timeout');
    try {
      const result = await execute(resolvedExecutable, args, { timeoutMs, cwd: request.cwd, signal: request.signal, env });
      if (performance.now() >= deadline) throw failure('Timeout');
      if (result.code !== 0) throw failure('ProbeFailed');
      return result.stdout ?? '';
    } catch (error) { throw failure(error.code === 'Timeout' ? 'Timeout' : 'ProbeFailed'); }
  }
  const version = await stage('version', async () => {
    const versionText = await command(['--version']);
    const value = versionText.match(/\bcodex(?:-cli)?\s+([\w.+-]+)/i)?.[1];
    if (!value) throw failure('ProbeFailed');
    return value;
  }, version => ({version}));
  const help = await stage('help', () => command(['--help']));
  const supportsResume = /\bresume\b/.test(help);
  const resumeHelp = supportsResume ? await stage('resume-help', () => command(['resume', '--help'])) : '';
  const capabilities = {
    listSessions: true, newSession: /\bexec\b/.test(help),
    resumeExact: /\bSESSION_ID\b/.test(resumeHelp),
    identityEvents: false, titleEvents: false, gracefulExit: false,
  };
  log.debug('agent_probe_stage_complete', { ...fields, phase: 'capabilities', version, ...capabilities, ok: true });
  return { configuredPath, resolvedExecutable, version, capabilities };
}


export { prepare, installationPlan, cleanupPlan } from './codex-launch.mjs';
