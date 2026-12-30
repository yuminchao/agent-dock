import path from 'node:path';
import { stat, readFile } from 'node:fs/promises';
import { runProcess } from '../common/process.mjs';
import { listSessions as readCatalog } from './opencode-catalog.mjs';

/** 探测已验证入口后只读列出本机目录。
 * Args: request 为标准请求；runtime 提供可测试探测器与读取环境。
 * Returns: 绑定版本的目录页。
 * Raises: 探测或目录读取错误。
 */
export async function listSessions(request, runtime = {}) {
  const verified = await (runtime.probe ?? probe)(request, runtime);
  return readCatalog(request, { ...runtime, verifiedVersion: verified.version });
}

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
      for (const name of ['opencode.exe', 'opencode.cmd', 'opencode.bat']) {
        const candidate = path.join(dir, name);
        if (await exists(candidate)) { entry = candidate; break; }
      }
      if (entry) break;
    }
  }
  if (!entry || !path.isAbsolute(entry) || !await exists(entry)) throw failure('ClientNotFound');
  if (/\.exe$/i.test(entry)) return entry;
  const resolveShim = async shimPath => {
    let template;
    try {
      if ((await stat(shimPath)).size > 65536) throw failure('UnsupportedClientEntry');
      template = (await readShim(shimPath, 'utf8')).replaceAll('\\', '/');
    } catch { throw failure('UnsupportedClientEntry'); }
    if (!template.includes('opencode-ai/bin/opencode')) throw failure('UnsupportedClientEntry');
    const candidate = path.join(path.dirname(shimPath), 'node_modules', 'opencode-ai', 'bin', 'opencode.exe');
    if (await exists(candidate)) return candidate;
    throw failure('UnsupportedClientEntry');
  };
  if (/\.(cmd|bat)$/i.test(entry)) return resolveShim(entry);
  if (path.extname(entry) === '') {
    try {
      return await resolveShim(entry);
    } catch (directError) {
      for (const ext of ['.exe', '.cmd', '.bat']) {
        const sibling = entry + ext;
        if (!await exists(sibling)) continue;
        if (ext === '.exe') return sibling;
        return resolveShim(sibling);
      }
      throw directError;
    }
  }
  throw failure('UnsupportedClientEntry');
}

/** 只读探测 OpenCode 版本与帮助能力，共享五秒执行期限。
 * Args:
 *   request: 客户端配置、工作目录与取消信号。
 *   runtime: 可注入环境及无 shell 进程执行器。
 * Returns: 配置路径、解析路径、版本和有证据的能力。
 * Raises: ClientNotFound、UnsupportedClientEntry、UnsupportedVersion、ProbeFailed 或 Timeout。
 */
export async function probe(request, runtime = {}) {
  const deadline = performance.now() + 5000;
  const env = runtime.env ?? process.env;
  const configuredPath = request.client.configuredPath;
  const resolvedExecutable = await resolveEntry(configuredPath, env, runtime.readFile ?? readFile);
  const execute = runtime.runProcess ?? runProcess;
  async function command(args) {
    const timeoutMs = Math.floor(deadline - performance.now());
    if (timeoutMs <= 0) throw failure('Timeout');
    try {
      const result = await execute(resolvedExecutable, args, { timeoutMs, cwd: request.cwd, signal: request.signal, env });
      if (performance.now() >= deadline) throw failure('Timeout');
      if (result.code !== 0) throw failure('ProbeFailed');
      return [result.stdout ?? '', result.stderr ?? ''].join('\n');
    } catch (error) { throw failure(['Timeout', 'Cancelled'].includes(error.code) ? error.code : 'ProbeFailed'); }
  }
  const versionText = await command(['--version']);
  const version = versionText.match(/(?:^|\s)(?:opencode\s+)?(\d+\.\d+\.\d+)\b/i)?.[1];
  if (!version) throw failure('UnsupportedVersion');
  const help = (await command(['--help'])).replace(/\x1b\[[0-9;]*m/g, '');
  const known = ['1.17.11', '1.19.5'].includes(version);
  const tui = /(?:start|launch).*tui|\[project\]/i.test(help);
  return { configuredPath, resolvedExecutable, version, capabilities: {
    listSessions: known, newSession: known && tui,
    resumeExact: known && tui && /--session\b/.test(help),
    identityEvents: false, titleEvents: false, gracefulExit: false,
  } };
}

export { prepare, installationPlan, cleanupPlan } from './opencode-launch.mjs';
