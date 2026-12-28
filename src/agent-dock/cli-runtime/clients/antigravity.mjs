import path from 'node:path';
import { realpath, stat } from 'node:fs/promises';
import { createHash } from 'node:crypto';
import { runProcess } from '../common/process.mjs';
import { createOwnedPlan, cleanupOwnedPlan, memoryBridgeArgs } from '../common/resources.mjs';
import { nativeProjectPath, applicationRootFromModule } from './codex-launch.mjs';
import { installWorkspaceIntegration } from './antigravity-config.mjs';
import { listSessions as readCatalog } from './antigravity-catalog.mjs';

const failure = code => Object.assign(new Error(code), { code });
export const conversationIdPattern = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/i;

/** 解析并验证官方交互入口及恢复参数。
 * Args: request 为运行时请求，runtime 为环境及命令执行依赖。
 * Returns: 入口、版本、受支持能力。
 * Raises: 路径无效、客户端不存在或探测失败。
 */
export async function probe(request, runtime = {}) {
  const env = runtime.env ?? process.env;
  const configured = request.client.configuredPath;
  const pathKey = Object.keys(env).find(key => key.toLowerCase() === 'path');
  const candidates = configured ? [configured] : (env[pathKey] ?? '').split(path.delimiter)
    .map(directory => directory.replace(/^"|"$/g, ''))
    .filter(directory => path.isAbsolute(directory))
    .map(directory => path.join(directory, 'agy.exe'));
  if (!configured && env.LOCALAPPDATA && path.isAbsolute(env.LOCALAPPDATA)) {
    candidates.push(path.join(env.LOCALAPPDATA, 'agy', 'bin', 'agy.exe'));
  }
  let executable;
  for (const candidate of candidates) {
    if (!path.isAbsolute(candidate) || path.extname(candidate).toLowerCase() !== '.exe') {
      throw failure('UnsupportedClientEntry');
    }
    try {
      const resolved = await realpath(candidate);
      if (path.extname(resolved).toLowerCase() === '.exe' && (await stat(resolved)).isFile()) {
        executable = resolved;
        break;
      }
    } catch (error) {
      if (!['ENOENT', 'ENOTDIR'].includes(error.code)) throw error;
    }
  }
  if (!executable) throw failure('ClientNotFound');
  const run = runtime.runProcess ?? runProcess;
  const options = { env, signal: request.signal ?? runtime.signal, timeoutMs: 2000, maxBytes: 65536 };
  const versionReply = await run(executable, ['--version'], options);
  const help = await run(executable, ['--help'], options);
  const version = (versionReply.stdout ?? '').trim().match(/^(?:agy(?: version)?\s+)?v?(\d+\.\d+\.\d+(?:[-+][\w.-]+)?)$/i)?.[1];
  if (versionReply.code !== 0 || !version || help.code !== 0 ||
      !/^\s*--conversation\s+/m.test((help.stdout ?? '') + '\n' + (help.stderr ?? ''))) {
    throw failure('UnsupportedVersion');
  }
  return { configuredPath: configured || executable, resolvedExecutable: executable, version,
    capabilities: { listSessions: true, newSession: true, resumeExact: true,
      identityEvents: true, titleEvents: false, gracefulExit: false } };
}

/** 探测已验证入口后只读列出 Antigravity 本机会话目录。
 * Args: request 为标准目录请求；runtime 提供可测试探测器与环境。
 * Returns: 符合协议的目录页。
 * Raises: 探测或目录读取错误。
 */
export async function listSessions(request, runtime = {}) {
  await (runtime.probe ?? probe)(request, runtime);
  return readCatalog(request, runtime);
}

/** 生成以项目为工作目录的原生终端启动计划。
 * Args: request 为宿主已授权的启动请求，runtime 为测试依赖。
 * Returns: 计划标识与经探测的客户端。
 * Raises: 会话身份、项目路径、启动资源或计划验证错误。
 */
export async function prepare(request, runtime = {}) {
  const resume = request.operation === 'prepare-resume';
  const id = request.session.nativeSessionId;
  if (resume ? !conversationIdPattern.test(id ?? '') : id !== undefined) throw failure('InvalidNativeSessionId');
  let cwd;
  try {
    cwd = await realpath(nativeProjectPath(request.scope.projectPath));
    if (!(await stat(cwd)).isDirectory()) throw failure('InvalidProjectPath');
  } catch { throw failure('InvalidProjectPath'); }
  const { configuredPath, resolvedExecutable, version } = await probe(request, runtime);
  const environment = {};
  if (request.hostIntegration) {
    const root = runtime.applicationRoot ?? applicationRootFromModule(import.meta.url);
    const script = path.join(root, 'cli-runtime', 'clients', 'antigravity-bridge.mjs');
    const node = runtime.nodeExecutable ?? process.execPath;
    const bridge = path.join(root, 'agent-dock-mcp.exe');
    try {
      for (const resource of [script, node, ...(request.hostIntegration.memoryPipe ? [bridge] : [])]) {
        if (!path.isAbsolute(resource) || !(await stat(resource)).isFile()) throw failure('RuntimeResourceMissing');
      }
    } catch { throw failure('RuntimeResourceMissing'); }
    try {
      await installWorkspaceIntegration(cwd, node, script, request.hostIntegration.memoryPipe ? bridge : undefined);
    } catch { throw failure('InvalidConfig'); }
    environment.AGENT_DOCK_EVENT_PIPE = request.hostIntegration.eventPipe;
    if (request.hostIntegration.memoryPipe) {
      environment.AGENT_DOCK_AGY_MCP_EXE = bridge;
      environment.AGENT_DOCK_AGY_MCP_ARGS = JSON.stringify(memoryBridgeArgs(request));
    }
  }
  const launch = { configuredPath, resolvedExecutable, version, cwd, mode: resume ? 'resume' : 'new',
    argv: resume ? ['--conversation', id] : [], allowedEnvironmentChanges: environment,
    ...(resume ? { expectedNativeSessionId: id } : {}) };
  const { launchPlanId } = await createOwnedPlan(request, launch);
  return { launchPlanId, configuredPath, resolvedExecutable, version };
}

/** 返回官方安装说明，供客户端缺失时展示。
 * Args: 无。Returns: 手动安装策略。
 */
export function installationPlan() {
  const strategy = { title: '安装 Antigravity CLI', officialSource: 'https://antigravity.google/docs/cli-getting-started',
    scope: 'user', prerequisites: ['Windows x64'], steps: [{ tool: 'manual', argv: [],
      description: '按 Google 官方指引安装 agy。安装后使用新终端测试 agy --version，再返回 Agent Dock。' }] };
  return { launchPlanId: createHash('sha256').update(JSON.stringify(strategy)).digest('hex'), strategy };
}

export const cleanupPlan = cleanupOwnedPlan;
