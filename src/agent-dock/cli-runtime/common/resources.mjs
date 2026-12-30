import * as fs from 'node:fs/promises';
import path from 'node:path';
import { createHash } from 'node:crypto';
import { rejectDuplicateKeys } from './strict-json.mjs';

const PLAN = 'launch-plan.json';
const MANIFEST = 'owned-resources.json';
const RECEIPT = 'execution-receipt.json';
const MAX_FILE_BYTES = 1024 * 1024;
const MAX_MAPPED_FILES = 8192;
const MAX_RELATIVE_PATH_BYTES = 1024;
const utf8 = new TextDecoder('utf-8', { fatal: true });
const hash = value => createHash('sha256').update(value).digest('hex');
const canonical = value => JSON.stringify(value, (_, item) => {
  if (item && typeof item === 'object' && !Array.isArray(item)) {
    return Object.fromEntries(Object.keys(item).sort().map(key => [key, item[key]]));
  }
  return item;
});

function fail() {
  throw Object.assign(new Error('Owned resource validation failed'), { code: 'OwnedResourceInvalid' });
}

function text(value) {
  return typeof value === 'string' && value.length > 0 && !value.includes('\0');
}

/** 校验可跨进程复用的完整归属结构。
 * Args: request 为准备、读取或清理请求。
 * Returns: 无返回值。
 * Raises: 关键身份缺失、代次无效或操作无效时抛出验证错误。
 */
function validateRequest(request) {
  if (!request || !['prepare-new', 'prepare-resume', 'cleanup-plan'].includes(request.operation)
      || !text(request.requestId) || !text(request.client?.kind)
      || (typeof request.client?.configuredPath !== 'string' || request.client.configuredPath.includes('\0')) || !text(request.scope?.workspaceId)
      || !text(request.scope?.agentId) || !text(request.scope?.projectPath)
      || !path.isAbsolute(request.scope.projectPath) || !text(request.session?.appSessionId)
      || !text(request.instance?.id) || !Number.isSafeInteger(request.instance?.generation)
      || request.instance.generation < 1 || !text(request.privateResourceDirectory)
      || !path.isAbsolute(request.privateResourceDirectory)) fail();
  if (request.operation === 'prepare-resume' && !text(request.session.nativeSessionId)) fail();
  if (request.session.nativeSessionId !== undefined && !text(request.session.nativeSessionId)) fail();
}

function owner(request) {
  return {
    operationId: request.requestId,
    client: request.client,
    scope: request.scope,
    session: request.session,
    instance: request.instance
  };
}

function relative(value) {
  if (typeof value !== 'string') fail();
  if (Buffer.byteLength(value, 'utf8') > MAX_RELATIVE_PATH_BYTES || !value.isWellFormed()) fail();
  const normalized = value.replaceAll('\\', '/');
  const unsafeSegment = segment => !segment || segment === '.' || segment === '..'
    || /[. ]$/.test(segment) || /^(con|prn|aux|nul|com[1-9]|lpt[1-9])(\.|$)/i.test(segment);
  if (!normalized || /[:\0]/.test(normalized) || normalized.split('/').some(unsafeSegment)) fail();
  return normalized;
}

/** 逐级验证目录，拒绝符号链接和非目录。
 * Args: target 为绝对目录。
 * Returns: 规范目录路径。
 * Raises: 文件系统错误或归属验证错误。
 */
export async function directory(target) {
  if (!path.isAbsolute(target)) fail();
  const absolute = path.resolve(target);
  let current = path.parse(absolute).root;
  for (const part of absolute.slice(current.length).split(path.sep).filter(Boolean)) {
    current = path.join(current, part);
    const stat = await fs.lstat(current);
    if (stat.isSymbolicLink() || !stat.isDirectory()) fail();
  }
  return fs.realpath(absolute);
}

/** 使用文件句柄核验普通文件身份后读取。
 * Args: root 为规范根目录，name 为受控相对路径。
 * Returns: UTF8 文本。
 * Raises: 路径、文件类型、身份不符或读取错误。
 */
export async function readFile(root, name) {
  const target = path.join(root, relative(name));
  await directory(path.dirname(target));
  const before = await fs.lstat(target);
  if (!before.isFile() || before.isSymbolicLink()) fail();
  const handle = await fs.open(target, 'r');
  try {
    const after = await handle.stat();
    if (before.dev !== after.dev || before.ino !== after.ino || after.size > MAX_FILE_BYTES) fail();
    const buffer = Buffer.alloc(MAX_FILE_BYTES + 1);
    let length = 0;
    while (length < buffer.length) {
      const { bytesRead } = await handle.read(buffer, length, buffer.length - length, null);
      if (bytesRead === 0) break;
      length += bytesRead;
    }
    if (length > MAX_FILE_BYTES) fail();
    return utf8.decode(buffer.subarray(0, length));
  } finally {
    await handle.close();
  }
}

function parse(value) {
  const result = JSON.parse(value);
  rejectDuplicateKeys(value);
  return result;
}

function identity(plan, entries, owned) {
  return hash(canonical({ plan, entries, owner: owned }));
}

function serializeMetadata(value) {
  const serialized = JSON.stringify(value);
  if (Buffer.byteLength(serialized, 'utf8') > MAX_FILE_BYTES) fail();
  return serialized;
}

/** 在任何删除前验证全部清单、归属、文件和内容标识。
 * Args: request 为含原操作身份与计划 ID 的请求。
 * Returns: 规范根目录、manifest 和 plan。
 * Raises: 文件缺失、内容篡改或归属不符。
 */
async function validate(request) {
  validateRequest(request);
  if (!text(request.launchPlanId)) fail();
  const root = await directory(request.privateResourceDirectory);
  const manifest = parse(await readFile(root, MANIFEST));
  if (manifest.manifestVersion !== 1 || manifest.launchPlanId !== request.launchPlanId
      || canonical(manifest.owner) !== canonical(owner(request))
      || manifest.canonicalResourceDirectory !== root || !Array.isArray(manifest.files)) fail();
  const seen = new Set();
  let plan;
  for (const item of manifest.files) {
    const name = relative(item.path);
    const key = name.toLowerCase();
    if (seen.has(key) || key === MANIFEST) fail();
    seen.add(key);
    const content = await readFile(root, name);
    if (hash(content) !== item.sha256) fail();
    if (name === PLAN) plan = parse(content);
  }
  if (!plan || plan.launchPlanId !== request.launchPlanId || plan.planVersion !== 1
      || plan.ownedResourceManifest !== MANIFEST) fail();
  const { launchPlanId, ...base } = plan;
  const entries = manifest.files.filter(file => file.path !== PLAN);
  if (identity(base, entries, manifest.owner) !== launchPlanId) fail();
  validateNativeIdentity(request, plan);
  if (plan.executionReceipt !== RECEIPT) fail();
  let receiptExists = false;
  try {
    const receipt = await readFile(root, RECEIPT);
    if (receipt !== receiptContent(plan.launchPlanId, manifest.owner)) fail();
    receiptExists = true;
  } catch (error) {
    if (error.code !== 'ENOENT') throw error;
  }
  return { root, manifest, plan, receiptExists };
}

function validateNativeIdentity(request, launch) {
  if (launch.allowedEnvironmentRemovals !== undefined && (!Array.isArray(launch.allowedEnvironmentRemovals) || launch.allowedEnvironmentRemovals.some(key => typeof key !== 'string' || !/^[A-Z_][A-Z0-9_]*$/.test(key) || Object.hasOwn(launch.allowedEnvironmentChanges ?? {},key)) || new Set(launch.allowedEnvironmentRemovals).size !== launch.allowedEnvironmentRemovals.length)) fail();
  if (launch.nativeIdentityOrigin !== undefined && launch.nativeIdentityOrigin !== 'generated') fail();
  if (request.session.nativeSessionId !== undefined) {
    if (launch.expectedNativeSessionId !== request.session.nativeSessionId || launch.nativeIdentityOrigin !== undefined) fail();
  } else if (launch.nativeIdentityOrigin === 'generated') {
    if (launch.mode !== 'new' || !text(launch.expectedNativeSessionId)) fail();
  } else if (launch.expectedNativeSessionId !== undefined) {
    fail();
  }
}

/** 创建仅属于请求的启动计划，不覆盖现有资源。
 * Args: request 为已验证请求；launch 为启动参数；files 为 UTF8 文件映射。
 * Returns: 计划 ID、计划路径和清单路径。
 * Raises: 路径、归属、内容不符或文件系统错误。
 */
export async function createOwnedPlan(request, launch, files = {}) {
  validateRequest(request);
  if (!['prepare-new', 'prepare-resume'].includes(request.operation)) fail();
  validateNativeIdentity(request, launch);
  const mappedFiles = Object.entries(files);
  if (mappedFiles.length > MAX_MAPPED_FILES) fail();
  const entries = [];
  const contents = new Map();
  const seen = new Set([PLAN, MANIFEST, RECEIPT]);
  for (const [key, value] of mappedFiles) {
    const name = relative(key);
    if (seen.has(name.toLowerCase()) || typeof value !== 'string'
        || Buffer.byteLength(value, 'utf8') > MAX_FILE_BYTES || !value.isWellFormed()) fail();
    seen.add(name.toLowerCase());
    entries.push({ path: name, sha256: hash(value) });
    contents.set(name, value);
  }
  entries.sort((a, b) => a.path.localeCompare(b.path));
  const base = {
    planVersion: 1, operationId: request.requestId, scope: request.scope,
    session: request.session, instance: request.instance
  };
  for (const key of ['configuredPath', 'resolvedExecutable', 'version', 'argv', 'cwd',
    'mode', 'nativeIdentityOrigin', 'expectedNativeSessionId', 'allowedEnvironmentChanges', 'allowedEnvironmentRemovals']) {
    if (launch[key] !== undefined) base[key] = launch[key];
  }
  base.ownedResourceManifest = MANIFEST;
  base.executionReceipt = RECEIPT;
  const launchPlanId = identity(base, entries, owner(request));
  const target = path.resolve(request.privateResourceDirectory);
  const parentRoot = await directory(path.dirname(target));
  let root;
  try {
    root = await directory(target);
  } catch (error) {
    if (error.code !== 'ENOENT') throw error;
    root = path.join(parentRoot, path.basename(target));
  }
  // 元数据必须在首次 mkdir/write 前完整序列化，避免自产资源超出读取边界。
  const serializedPlan = serializeMetadata({ ...base, launchPlanId });
  const serializedManifest = serializeMetadata({
    manifestVersion: 1, launchPlanId, owner: owner(request), canonicalResourceDirectory: root,
    files: [{ path: PLAN, sha256: hash(serializedPlan) }, ...entries]
  });
  let created = false;
  try {
    await fs.mkdir(target);
    created = true;
  } catch (error) {
    if (error.code !== 'EEXIST') throw error;
  }
  if (await directory(target) !== root) fail();
  const result = {
    launchPlanId, planPath: path.join(root, PLAN), manifestPath: path.join(root, MANIFEST)
  };
  if (!created && (await fs.readdir(root)).length) {
    await validate({ ...request, launchPlanId });
    return result;
  }
  const written = [];
  const dirs = [];
  try {
    contents.set(PLAN, serializedPlan);
    for (const [name, value] of contents) {
      let parent = root;
      for (const part of name.split('/').slice(0, -1)) {
        parent = path.join(parent, part);
        try {
          await fs.mkdir(parent);
          dirs.push(parent);
        } catch (error) {
          if (error.code !== 'EEXIST') throw error;
        }
        await directory(parent);
      }
      const dest = path.join(root, name);
      await fs.writeFile(dest, value, { flag: 'wx' });
      written.push(dest);
    }
    await fs.writeFile(result.manifestPath, serializedManifest, { flag: 'wx' });
    written.push(result.manifestPath);
    return result;
  } catch (error) {
    for (const file of written.reverse()) await fs.unlink(file).catch(() => {});
    for (const dir of dirs.reverse()) await fs.rmdir(dir).catch(() => {});
    if (created) await fs.rmdir(root).catch(() => {});
    throw error;
  }
}

/** 读取并完整核验计划。
 * Args: request 为含原请求归属和计划 ID 的请求。
 * Returns: 已解析启动计划。
 * Raises: 归属、哈希、路径或文件系统错误。
 */
export async function readOwnedPlan(request) {
  return (await validate(request)).plan;
}

const RETRYABLE_FS_CODES = new Set(['EBUSY', 'EPERM', 'EACCES']);

/** 针对 Windows 子进程退出后的短暂句柄占用，对文件或目录删除执行有限退避重试。
 * Args: action 为删除回调；ignoreCodes 为可视为幂等成功的错误码。
 * Returns: 删除完成后的 Promise。
 * Raises: 非可重试或重试耗尽后的原始文件系统错误。
 */
async function removeWithRetry(action, ignoreCodes = new Set()) {
  const delays = [50, 100, 200, 400];
  for (let attempt = 0; ; attempt++) {
    try {
      await action();
      return;
    } catch (error) {
      if (ignoreCodes.has(error?.code)) return;
      if (!RETRYABLE_FS_CODES.has(error?.code) || attempt >= delays.length) throw error;
      await new Promise(resolve => setTimeout(resolve, delays[attempt]));
    }
  }
}

/** 全量验证后仅删除登记文件，保留额外文件。
 * Args: request 为含原请求归属和计划 ID 的请求。
 * Returns: 空对象。
 * Raises: 验证失败或文件删除失败。
 */
export async function cleanupOwnedPlan(request) {
  validateRequest(request);
  let validated;
  try {
    validated = await validate(request);
  } catch (error) {
    if (error?.code === 'ENOENT') return {};
    throw error;
  }
  const { root, manifest, receiptExists } = validated;
  for (const item of manifest.files) {
    await removeWithRetry(() => fs.unlink(path.join(root, relative(item.path))), new Set(['ENOENT']));
  }
  await removeWithRetry(() => fs.unlink(path.join(root, MANIFEST)), new Set(['ENOENT']));
  if (receiptExists) {
    await removeWithRetry(() => fs.unlink(path.join(root, RECEIPT)), new Set(['ENOENT']));
  }
  const dirs = new Set(manifest.files.flatMap(file => {
    let parent = path.dirname(relative(file.path));
    const result = [];
    while (parent !== '.') {
      result.push(parent);
      parent = path.dirname(parent);
    }
    return result;
  }));
  const ignoredDirCodes = new Set(['ENOTEMPTY', 'ENOENT']);
  for (const dir of [...dirs].sort((a, b) => b.length - a.length)) {
    await removeWithRetry(() => fs.rmdir(path.join(root, dir)), ignoredDirCodes);
  }
  await removeWithRetry(() => fs.rmdir(root), ignoredDirCodes);
  return {};
}

function receiptContent(launchPlanId, owned) {
  return canonical({ receiptVersion: 1, launchPlanId, owner: owned });
}

/** 原子领取一次执行权，保留与不可变计划绑定的归属凭据。
 * Args: request 为完整计划归属与计划 ID。
 * Returns: 已核验的启动计划。
 * Raises: 验证失败、重复领取或文件系统错误。
 */
export async function consumeOwnedPlan(request) {
  const { root, manifest, plan } = await validate(request);
  await fs.writeFile(path.join(root, RECEIPT), receiptContent(plan.launchPlanId, manifest.owner), { flag: 'wx' });
  return (await validate(request)).plan;
}
/** 从可信启动计划传递记忆日志归属。
 * Args: request 为当前会话的启动请求。
 * Returns: 记忆 MCP 桥的启动参数。
 */
export function memoryBridgeArgs(request) {
  const { memoryPipe, hostPid } = request.hostIntegration;
  const identity = {
    workspace_id: request.scope.workspaceId,
    session_id: request.session.appSessionId,
    generation: request.instance.generation,
  };
  return ['--pipe', memoryPipe, '--host-pid', String(hostPid), '--audit-context', JSON.stringify(identity)];
}
