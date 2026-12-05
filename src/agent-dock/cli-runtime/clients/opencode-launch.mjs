import path from 'node:path';

import { pathToFileURL, fileURLToPath } from 'node:url';
import { stat, realpath, readFile } from 'node:fs/promises';
import { createHash } from 'node:crypto';
import { createOwnedPlan, cleanupOwnedPlan, memoryBridgeArgs } from '../common/resources.mjs';
import { probe } from './opencode.mjs';

const fail = code => { throw Object.assign(new Error(code), { code }); };
const pipe = value => typeof value === 'string' && value.startsWith('\\\\.\\pipe\\agent-dock-') && !/[\r\n\0]/.test(value) && !value.slice(20).includes('\\');

/** 生成受归属校验的 OpenCode 启动计划，不执行交互客户端。
 * Args: request 为准备请求；runtime 为可信测试依赖。
 * Returns: 协议规定的计划标识与入口信息。
 * Raises: 上下文、版本、资源或归属验证错误。
 */
export async function prepare(request, runtime = {}) {
  const verified = await (runtime.probe ?? probe)(request, runtime);
  const resume = request.operation === 'prepare-resume';
  if (!['1.17.11', '1.19.5'].includes(verified.version) || !verified.capabilities[resume ? 'resumeExact' : 'newSession']) fail('UnsupportedVersion');
  if (resume ? (!/^ses_[a-zA-Z0-9]+$/.test(request.session.nativeSessionId ?? '') || request.session.nativeSessionId.length > 128) : request.session.nativeSessionId !== undefined) fail('InvalidNativeSessionId');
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
  const resources = ['plugin.mjs','capture-core.mjs','capture-transport.mjs','vendor/jsonc-parser/lib/umd/main.js','vendor/jsonc-parser/lib/umd/impl/parser.js','vendor/jsonc-parser/lib/umd/impl/scanner.js','vendor/jsonc-parser/lib/umd/impl/string-intern.js','vendor/jsonc-parser/lib/umd/impl/format.js','vendor/jsonc-parser/lib/umd/impl/edit.js'];
  for (const resource of [node, ...resources.map(name => path.join(root,'adapters/opencode',name)), ...(host.memoryPipe ? [bridge] : [])]) {
    try { if (!path.isAbsolute(resource) || !(await stat(resource)).isFile()) fail('RuntimeResourceMissing'); }
    catch { fail('RuntimeResourceMissing'); }
  }
  const { mergeConfig } = await import(pathToFileURL(path.join(root,'adapters/opencode/capture-core.mjs')).href);
  const env = runtime.env ?? process.env;
  let config;
  try { config = mergeConfig(env.OPENCODE_CONFIG_CONTENT, pathToFileURL(path.join(root,'adapters/opencode/plugin.mjs')).href); }
  catch { fail('InvalidConfig'); }
  if (host.memoryPipe) config.mcp = {...config.mcp, agent_dock_memory: {type:'local', command:[bridge, ...memoryBridgeArgs(request)],enabled:true}};
  const changes = {OPENCODE_CONFIG_CONTENT:JSON.stringify(config),AGENT_DOCK_EVENT_PIPE:host.eventPipe,AGENT_DOCK_CLIENT_VERSION:verified.version};
  if (resume) changes.AGENT_DOCK_NATIVE_SESSION_ID = request.session.nativeSessionId;
  const launch = {configuredPath:request.client.configuredPath,resolvedExecutable:verified.resolvedExecutable,version:verified.version,argv:resume?['--session',request.session.nativeSessionId]:[],cwd,mode:resume?'resume':'new',allowedEnvironmentChanges:changes,allowedEnvironmentRemovals:!resume && Object.hasOwn(env,'AGENT_DOCK_NATIVE_SESSION_ID')?['AGENT_DOCK_NATIVE_SESSION_ID']:[]};
  if (resume) launch.expectedNativeSessionId=request.session.nativeSessionId;
  const { launchPlanId } = await createOwnedPlan(request, launch);
  return { launchPlanId, configuredPath: launch.configuredPath, resolvedExecutable: launch.resolvedExecutable, version: launch.version };
}

/** 返回稳定的只读官方安装说明。
 * Args: 无。
 * Returns: 策略及其内容摘要标识。
 */
export function installationPlan() {
  const strategy = { title: '安装 OpenCode CLI 1.19.5', officialSource: 'https://github.com/anomalyco/opencode/tree/v1.19.5', scope: 'user', prerequisites: ['Node.js 与 npm', '用户可写的 npm 全局目录'], steps: [{ tool: 'npm', argv: ['install', '-g', 'opencode-ai@1.19.5'], description: '在用户范围的 npm 前缀中安装官方 CLI。' }] };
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


