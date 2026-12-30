import path from 'node:path';
import { mode } from './memory-mode.mjs';

export const memoryMode = mode(true, true, true, false);
import { fileURLToPath } from 'node:url';
import { stat, realpath, readFile } from 'node:fs/promises';
import { createHash } from 'node:crypto';
import { createOwnedPlan, cleanupOwnedPlan, memoryBridgeArgs } from '../common/resources.mjs';
import { probe, kClaudePrefixArgs } from './claude-code.mjs';

const fail = code => { throw Object.assign(new Error(code), { code }); };
const pipe = value => typeof value === 'string' && value.startsWith('\\\\.\\pipe\\agent-dock-') && !/[\r\n\0]/.test(value) && !value.slice(20).includes('\\');

/** 生成受归属校验的 Claude 启动计划，不执行交互客户端。
 * Args: request 为准备请求；runtime 为可信测试依赖。
 * Returns: 协议规定的计划标识与入口信息。
 * Raises: 上下文、版本、资源或归属验证错误。
 */
export async function prepare(request, runtime = {}) {
  const verified = await (runtime.probe ?? probe)(request, runtime);
  const resume = request.operation === 'prepare-resume';
  if (typeof verified.version !== 'string' || !/^\d+\.\d+\.\d+/.test(verified.version) || !verified.capabilities?.[resume ? 'resumeExact' : 'newSession']) fail('UnsupportedVersion');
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
  const node = runtime.nodeExecutable ?? process.execPath;
  const files = {};
  for (const name of ['.claude-plugin/plugin.json', 'hooks/forward.cjs']) {
    try { files['plugin/' + name] = await readFile(path.join(root, 'adapters/claude-code', name), 'utf8'); }
    catch { fail('RuntimeResourceMissing'); }
  }
  try { files['common/memory-context.cjs'] = await readFile(path.join(root, 'adapters/common/memory-context.cjs'), 'utf8'); }
  catch { fail('RuntimeResourceMissing'); }
  for (const resource of [node, ...(host.memoryPipe ? [bridge] : [])]) {
    try { if (!path.isAbsolute(resource) || !(await stat(resource)).isFile()) fail('RuntimeResourceMissing'); }
    catch { fail('RuntimeResourceMissing'); }
  }
  const events = ['SessionStart', 'Stop', 'PostToolUse', 'SessionEnd'];
  if (['pending', 'confirmed'].includes(memoryMode)) events.splice(1, 0, 'UserPromptSubmit');
  files['plugin/hooks/hooks.json'] = JSON.stringify({ hooks: Object.fromEntries(events.map(event => [event, [{ hooks: [{ type: 'command', command: node, args: ['${CLAUDE_PLUGIN_ROOT}/hooks/forward.cjs'], timeout: event === 'UserPromptSubmit' ? 3 : 8 }] }]])) });
  const prefixArgs = Array.isArray(verified[kClaudePrefixArgs]) ? verified[kClaudePrefixArgs] : [];
  const argv = [...prefixArgs, '--plugin-dir', path.join(request.privateResourceDirectory, 'plugin')];
  if (host.memoryPipe) {
    const mcpServers = { agent_dock_memory: { type: 'stdio', command: bridge, args: memoryBridgeArgs(request) } };
    if (host.memoryPipe.endsWith('-bot')) {
      mcpServers.agent_dock_bot_history = { type: 'stdio', command: bridge,
        args: ['--pipe', host.memoryPipe + '-history', '--host-pid', String(host.hostPid), '--bot-history'] };
    }
    files['mcp.json'] = JSON.stringify({ mcpServers });
    argv.push('--mcp-config', path.join(request.privateResourceDirectory, 'mcp.json'));
  }
  const bytes = createHash('sha256').update(JSON.stringify({ operation: request.requestId, scope: request.scope, session: request.session, instance: request.instance }, (_, value) => value && typeof value === 'object' && !Array.isArray(value) ? Object.fromEntries(Object.keys(value).sort().map(key => [key, value[key]])) : value)).digest().subarray(0,16);
  bytes[6] = (bytes[6] & 15) | 64; bytes[8] = (bytes[8] & 63) | 128;
  const h = bytes.toString('hex');
  const id = resume ? request.session.nativeSessionId : `${h.slice(0,8)}-${h.slice(8,12)}-${h.slice(12,16)}-${h.slice(16,20)}-${h.slice(20)}`;
  argv.push(resume ? '--resume' : '--session-id', id);
  const launch = { configuredPath: request.client.configuredPath, resolvedExecutable: verified.resolvedExecutable, version: verified.version, argv, cwd, mode: resume ? 'resume' : 'new', expectedNativeSessionId: id, allowedEnvironmentChanges: { AGENT_DOCK_EVENT_PIPE: host.eventPipe } };
  if (!resume) launch.nativeIdentityOrigin = 'generated';
  const { launchPlanId } = await createOwnedPlan(request, launch, files);
  return { launchPlanId, configuredPath: launch.configuredPath, resolvedExecutable: launch.resolvedExecutable, version: launch.version };
}

/** 返回稳定的只读官方安装说明。
 * Args: 无。
 * Returns: 策略及其内容摘要标识。
 */
export function installationPlan() {
  const strategy = { title: '安装 Claude CLI', officialSource: 'https://code.claude.com/docs/en/setup', scope: 'user', prerequisites: ['Node.js 与 npm', '用户可写的 npm 全局目录'], steps: [{ tool: 'npm', argv: ['install', '-g', '@anthropic-ai/claude-code'], description: '在用户范围的 npm 前缀中安装官方 CLI。' }] };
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
