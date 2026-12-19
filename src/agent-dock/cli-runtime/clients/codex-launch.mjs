import path from 'node:path';
import { mode } from './memory-mode.mjs';

export const memoryMode = mode(true, true, false, false);
import { fileURLToPath } from 'node:url';
import { stat, realpath } from 'node:fs/promises';
import { createHash } from 'node:crypto';
import { createOwnedPlan, cleanupOwnedPlan, memoryBridgeArgs } from '../common/resources.mjs';
import { probe } from './codex.mjs';

const fail = code => { throw Object.assign(new Error(code), { code }); };
const toml = value => JSON.stringify(value);
const hookConfig = 'hooks.SessionStart=[{hooks=[{type="mcp_tool",server="agent_dock_hook",tool="forward_hook",timeout=8,input={event={hook_event_name="${hook_event_name}",session_id="${session_id}",cwd="${cwd}",transcript_path="${transcript_path}",source="${source}"}}}]}]';
const bindingHookConfig = 'hooks.Stop=[{hooks=[{type="mcp_tool",server="agent_dock_hook",tool="forward_hook",timeout=8,input={event={hook_event_name="${hook_event_name}",session_id="${session_id}",cwd="${cwd}",transcript_path="${transcript_path}"}}}]}]';
const pipe = value => typeof value === 'string' && value.startsWith('\\\\.\\pipe\\agent-dock-') && !/[\r\n\0]/.test(value) && !value.slice(20).includes('\\');

/** 生成受归属校验的 Codex 启动计划，不执行交互客户端。
 * Args: request 为准备请求；runtime 为可信测试依赖。
 * Returns: 协议规定的计划标识与入口信息。
 * Raises: 上下文、客户端能力、资源或归属验证错误。
 */
export async function prepare(request, runtime = {}) {
  const verified = await (runtime.probe ?? probe)(request, runtime);
  const resume = request.operation === 'prepare-resume';
  if (!verified.capabilities[resume ? 'resumeExact' : 'newSession']) fail('UnsupportedCapability');
  if (resume ? !/^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/i.test(request.session.nativeSessionId ?? '') : request.session.nativeSessionId !== undefined) fail('InvalidNativeSessionId');
  const host = request.hostIntegration;
  if (!host || !pipe(host.eventPipe) || !Number.isInteger(host.hostPid) || host.hostPid < 1 || host.hostPid > 4294967295 || (host.memoryPipe !== undefined && !pipe(host.memoryPipe))) fail('MissingHostIntegration');
  let cwd;
  try {
    const project = request.scope.projectPath;
    const native = nativeProjectPath(project);
    cwd = await realpath(native);
    if (!(await stat(cwd)).isDirectory()) fail('InvalidProjectPath');
  } catch { fail('InvalidProjectPath'); }
  const root = runtime.applicationRoot ?? applicationRootFromModule(import.meta.url);
  const bridge = path.join(root, 'agent-dock-mcp.exe');
  const hook = path.join(root, 'adapters', 'codex', 'hook-mcp.mjs');
  const node = runtime.nodeExecutable ?? process.execPath;
  for (const resource of [bridge, hook, node]) {
    try { if (!path.isAbsolute(resource) || !(await stat(resource)).isFile()) fail('RuntimeResourceMissing'); }
    catch { fail('RuntimeResourceMissing'); }
  }
  const argv = ['--no-daemon'];
  const config = (key, value) => argv.push('-c', `${key}=${toml(value)}`);
  if (host.memoryPipe) {
    config('mcp_servers.agent_dock_memory.command', bridge);
    config('mcp_servers.agent_dock_memory.args', memoryBridgeArgs(request));
    if (host.memoryPipe.endsWith('-bot')) {
      config('mcp_servers.agent_dock_bot_history.command', bridge);
      config('mcp_servers.agent_dock_bot_history.args', ['--pipe', host.memoryPipe + '-history', '--host-pid', String(host.hostPid), '--bot-history']);
    }
  }
  argv.push('--enable', 'hooks');
  config('mcp_servers.agent_dock_hook.command', node);
  config('mcp_servers.agent_dock_hook.args', [hook]);
  config('mcp_servers.agent_dock_hook.env_vars', ['AGENT_DOCK_EVENT_PIPE', 'CODEX_HOME']);
  if (memoryMode === 'opening') argv.push('-c', hookConfig);
  argv.push('-c', bindingHookConfig);
  if (resume) argv.push('resume', request.session.nativeSessionId);
  const launch = { configuredPath: request.client.configuredPath, resolvedExecutable: verified.resolvedExecutable, version: verified.version, argv, cwd, mode: resume ? 'resume' : 'new', allowedEnvironmentChanges: { AGENT_DOCK_EVENT_PIPE: host.eventPipe } };
  if (resume) launch.expectedNativeSessionId = request.session.nativeSessionId;
  const { launchPlanId } = await createOwnedPlan(request, launch);
  return { launchPlanId, configuredPath: launch.configuredPath, resolvedExecutable: launch.resolvedExecutable, version: launch.version };
}

/** 返回稳定的只读官方安装说明。
 * Args: 无。
 * Returns: 策略及其内容摘要标识。
 */
export function installationPlan() {
  const strategy = { title: '安装 Codex CLI', officialSource: 'https://developers.openai.com/codex/cli/', scope: 'user', prerequisites: ['Node.js 与 npm', '用户可写的 npm 全局目录'], steps: [{ tool: 'npm', argv: ['install', '-g', '@openai/codex'], description: '在用户范围的 npm 前缀中安装官方 CLI。' }] };
  return { launchPlanId: createHash('sha256').update(JSON.stringify(strategy)).digest('hex'), strategy };
}

/** 校验完整归属后清理计划登记资源。
 * Args: request 为携带原始 owner 的清理请求。
 * Returns: 空对象。
 * Raises: 归属验证或文件系统错误。
 */
export async function cleanupPlan(request) {
  return cleanupOwnedPlan(request);
}

/** 将 Windows 扩展路径转换为 Node 可读取路径。
 * Args: value 为宿主目录。
 * Returns: 普通盘符或 UNC 路径。
 */
export function nativeProjectPath(value) {
  const slash = String.fromCharCode(92);
  const prefix = slash + slash + '?' + slash;
  if (value.startsWith(prefix + 'UNC' + slash)) return slash + slash + value.slice(8);
  return value.startsWith(prefix) ? value.slice(4) : value;
}

/** 从发行布局中的客户端模块定位可信应用根。
 * Args: moduleUrl 为模块自身 URL。
 * Returns: 应用根绝对路径。
 */
export function applicationRootFromModule(moduleUrl) {
  return fileURLToPath(new URL('../../', moduleUrl));
}
