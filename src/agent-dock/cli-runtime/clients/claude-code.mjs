import { listSessions as readCatalog } from './claude-catalog.mjs';
import path from 'node:path';
import { stat, readFile } from 'node:fs/promises';
import { runProcess } from '../common/process.mjs';
import { createLogger } from '../common/logging.mjs';

const logger = createLogger();
const failure = (code, diagnostics) => Object.assign(new Error(code), { code, ...(diagnostics ? { diagnostics } : {}) });
const exists = async file => { try { return (await stat(file)).isFile(); } catch { return false; } };
const classifyExt = file => {
  const ext = path.extname(file).toLowerCase();
  if (!ext) return 'none';
  if (ext === '.exe' || ext === '.cmd' || ext === '.bat') return ext;
  return 'other';
};
export const kClaudePrefixArgs = Symbol('claudePrefixArgs');

async function resolveShimEntry(entry, readShim, nodeExecutable, isPosixShim) {
  const entryExt = classifyExt(entry);
  let template;
  try {
    if ((await stat(entry)).size > 65536) throw failure('UnsupportedClientEntry', { entryExt, rejectReason: 'shim_too_large' });
    template = (await readShim(entry, 'utf8')).replaceAll('\\', '/');
  } catch (error) {
    if (error?.code === 'UnsupportedClientEntry') throw error;
    throw failure('UnsupportedClientEntry', { entryExt, rejectReason: 'shim_unreadable' });
  }

  if (template.includes('@anthropic-ai/claude-code/bin/claude.exe')) {
    const candidate = path.join(path.dirname(entry), 'node_modules', '@anthropic-ai', 'claude-code', 'bin', 'claude.exe');
    if (await exists(candidate)) return { resolvedExecutable: candidate, prefixArgs: [], entryKind: 'npm-bin-exe' };
    throw failure('UnsupportedClientEntry', { entryExt, rejectReason: 'target_missing' });
  }

  if (template.includes('@anthropic-ai/claude-code/cli.js')) {
    const pkgDir = path.join(path.dirname(entry), 'node_modules', '@anthropic-ai', 'claude-code');
    const cliJs = path.join(pkgDir, 'cli.js');
    const pkgJson = path.join(pkgDir, 'package.json');
    if (!await exists(cliJs) || !await exists(pkgJson)) throw failure('UnsupportedClientEntry', { entryExt, rejectReason: 'target_missing' });
    let pkg;
    try { pkg = JSON.parse(await readShim(pkgJson, 'utf8')); } catch { throw failure('UnsupportedClientEntry', { entryExt, rejectReason: 'pkg_invalid' }); }
    if (pkg?.name !== '@anthropic-ai/claude-code') throw failure('UnsupportedClientEntry', { entryExt, rejectReason: 'pkg_invalid' });
    if (!nodeExecutable || !path.isAbsolute(nodeExecutable) || !await exists(nodeExecutable)) throw failure('UnsupportedClientEntry', { entryExt, rejectReason: 'node_missing' });
    return { resolvedExecutable: nodeExecutable, prefixArgs: [cliJs], entryKind: isPosixShim ? 'npm-posix-cli-js' : 'npm-cli-js' };
  }

  throw failure('UnsupportedClientEntry', { entryExt, rejectReason: 'template_mismatch' });
}

/** 解析绝对入口或 PATH 中的官方原生入口或 npm shim（无 shell 执行）。
 * Args:
 *   configuredPath: 用户配置路径。
 *   env: 独立的路径搜索环境。
 *   readShim: 可注入的文件读取函数。
 *   nodeExecutable: 可注入的 Node 可执行文件绝对路径。
 * Returns: 包含真实可执行文件路径、前置参数与入口类型的对象。
 * Raises: ClientNotFound 或 UnsupportedClientEntry。
 */
export async function resolveEntry(configuredPath, env, readShim = readFile, nodeExecutable = process.execPath) {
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
  if (/\.exe$/i.test(entry)) return { resolvedExecutable: entry, prefixArgs: [], entryKind: 'exe' };
  if (/\.(cmd|bat)$/i.test(entry)) return resolveShimEntry(entry, readShim, nodeExecutable, false);
  if (path.extname(entry) === '') {
    try {
      return await resolveShimEntry(entry, readShim, nodeExecutable, true);
    } catch (directError) {
      for (const ext of ['.exe', '.cmd', '.bat']) {
        const sibling = entry + ext;
        if (!await exists(sibling)) continue;
        if (ext === '.exe') return { resolvedExecutable: sibling, prefixArgs: [], entryKind: 'exe' };
        return resolveShimEntry(sibling, readShim, nodeExecutable, false);
      }
      throw directError;
    }
  }
  throw failure('UnsupportedClientEntry', { entryExt: classifyExt(entry), rejectReason: 'unsupported_ext' });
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
  const log = runtime.logger ?? logger;
  const fields = { clientKind: 'claude-code', requestId: request.requestId, operation: request.operation };
  const entrySource = configuredPath ? 'configured' : 'path';

  async function stage(phase, action, metadata) {
    const started = performance.now();
    const context = { ...fields, phase, timeoutMs: Math.max(0, Math.floor(deadline - started)) };
    log.debug('agent_probe_stage_start', context);
    try {
      const result = await action();
      log.debug('agent_probe_stage_complete', { ...context, ...metadata?.(result), durationMs: Math.round(performance.now() - started), ok: true });
      return result;
    } catch (error) {
      log.warn('agent_probe_stage_complete', { ...context, ...(error.diagnostics ?? {}), code: error.code ?? 'ProbeFailed', durationMs: Math.round(performance.now() - started), ok: false });
      throw error;
    }
  }

  const entry = await stage(
    'resolve-entry',
    () => resolveEntry(configuredPath, env, runtime.readFile ?? readFile, runtime.nodeExecutable ?? process.execPath),
    resolved => ({ entrySource, entryKind: resolved.entryKind }),
  );
  const execute = runtime.runProcess ?? runProcess;
  async function command(args) {
    const timeoutMs = Math.floor(deadline - performance.now());
    if (timeoutMs <= 0) throw failure('Timeout');
    try {
      const result = await execute(entry.resolvedExecutable, [...entry.prefixArgs, ...args], { timeoutMs, cwd: request.cwd, signal: request.signal ?? runtime.signal, env });
      if (performance.now() >= deadline) throw failure('Timeout');
      if (result.code !== 0) throw failure('ProbeFailed');
      return result.stdout ?? '';
    } catch (error) { throw failure(['Timeout', 'Cancelled'].includes(error.code) ? error.code : 'ProbeFailed'); }
  }
  const version = await stage('version', async () => {
    const versionText = await command(['--version']);
    const matched = versionText.match(/^(\d+\.\d+\.\d+)\s+\(Claude Code\)/)?.[1];
    if (!matched) throw failure('UnsupportedVersion');
    return matched;
  }, v => ({ version: v }));
  const help = await stage('help', () => command(['--help']));
  const capabilities = {
    listSessions: true,
    newSession: /--session-id\b/.test(help),
    resumeExact: /--resume\b/.test(help),
    identityEvents: false,
    titleEvents: false,
    gracefulExit: false,
  };
  log.debug('agent_probe_stage_complete', { ...fields, phase: 'capabilities', version, ...capabilities, ok: true });

  const result = { configuredPath, resolvedExecutable: entry.resolvedExecutable, version, capabilities };
  Object.defineProperty(result, kClaudePrefixArgs, { value: entry.prefixArgs, enumerable: false });
  return result;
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
