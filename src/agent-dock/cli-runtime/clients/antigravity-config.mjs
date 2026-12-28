import path from 'node:path';
import { lstat, mkdir, open, readFile, rename, unlink, link } from 'node:fs/promises';
import { randomUUID } from 'node:crypto';
import { setTimeout as delay } from 'node:timers/promises';
import { rejectDuplicateKeys } from '../common/strict-json.mjs';

const group = 'agent-dock';
const record = value => value && typeof value === 'object' && !Array.isArray(value);

/** 核验两个入口是否属于同一个 Agent Dock 发行目录。
 * Args: node 为运行时入口，script 为 Antigravity 转发脚本。
 * Returns: 是否匹配固定发行布局。
 */
function ownedRelease(node, script) {
  if (typeof node !== 'string' || typeof script !== 'string' || !path.isAbsolute(node) || !path.isAbsolute(script)) return false;
  const relativeNode = path.join('runtime', 'node', 'node.exe');
  const relativeScript = path.join('cli-runtime', 'clients', 'antigravity-bridge.mjs');
  const root = path.dirname(path.dirname(path.dirname(script)));
  const same = (left, right) => process.platform === 'win32' ? left.toLowerCase() === right.toLowerCase() : left === right;
  return same(path.normalize(node), path.join(root, relativeNode)) && same(path.normalize(script), path.join(root, relativeScript));
}

/** 识别旧版生成的两条相同钩子，保留有额外选项的用户配置。
 * Args: value 为现存配置组。
 * Returns: 是否可迁移。
 */
function ownedHooks(value) {
  if (!record(value) || Object.keys(value).length !== 2) return false;
  const { SessionStart, PreInvocation } = value;
  if (!Array.isArray(SessionStart) || SessionStart.length !== 1 ||
      !Array.isArray(PreInvocation) || PreInvocation.length !== 1) return false;
  const start = SessionStart[0];
  const before = PreInvocation[0];
  if (![start, before].every(handler => record(handler) && Object.keys(handler).length === 3 &&
      handler.type === 'command' && handler.timeout === 8 && typeof handler.command === 'string') ||
      start.command !== before.command) return false;
  const command = /^"([^"]+)" "([^"]+)" hook$/.exec(start.command);
  return !!command && ownedRelease(command[1], command[2]);
}

/** 识别旧版 Node 壳层或新版直连生成的 stdio MCP 配置。
 * Args: value 为现存 MCP 条目。
 * Returns: 是否可迁移。
 */
function ownedMcp(value) {
  if (!record(value) || Object.keys(value).length !== 2 || !Array.isArray(value.args)) return false;
  if (value.args.length === 2 && value.args[1] === 'mcp') {
    return ownedRelease(value.command, value.args[0]);
  }
  if (value.args.length === 1 && value.args[0] === '--from-env' &&
      typeof value.command === 'string' && path.isAbsolute(value.command)) {
    const base = path.basename(value.command);
    return process.platform === 'win32' ? base.toLowerCase() === 'agent-dock-mcp.exe' : base === 'agent-dock-mcp.exe';
  }
  return false;
}

/** 将当前应用的钩子与 MCP 注册到该项目，保留同文件的其他配置。
 * Args: cwd 为真实项目目录，node 和 script 为受信任的发行文件，bridge 为可选的 agent-dock-mcp.exe 直连路径。
 * Returns: 无。
 * Raises: 配置冲突、链接、并发修改或文件系统错误。
 */
export async function installWorkspaceIntegration(cwd, node, script, bridge) {
  const directory = path.join(cwd, '.agents');
  await mkdir(directory, { recursive: true });
  const info = await lstat(directory);
  if (info.isSymbolicLink() || !info.isDirectory()) throw new Error('Invalid workspace agent directory');
  const lockPath = path.join(directory, '.agent-dock-config.lock');
  const deadline = performance.now() + 1000;
  let lock;
  while (!lock) {
    try { lock = await open(lockPath, 'wx'); }
    catch (error) {
      if (error.code !== 'EEXIST' || performance.now() >= deadline) throw error;
      await delay(25);
    }
  }
  try {
    const command = '"' + node + '" "' + script + '" hook';
    const handler = { type: 'command', command, timeout: 8 };
    const updateHooks = await prepareMerge(directory, 'hooks.json', [], group, {
      SessionStart: [handler], PreInvocation: [handler],
    }, ownedHooks);
    const mcpEntry = bridge
      ? { command: bridge, args: ['--from-env'] }
      : { command: node, args: [script, 'mcp'] };
    const updateMcp = await prepareMerge(directory, 'mcp_config.json', ['mcpServers'], 'agent_dock_memory', mcpEntry, ownedMcp);
    if (updateHooks) await updateHooks();
    if (updateMcp) await updateMcp();
  } finally {
    await lock.close();
    await unlink(lockPath);
  }
}

/** 校验本应用的配置键并准备同目录原子替换。
 * Args: directory 和 name 指定配置，parents 和 key 为配置键，value 为固定配置，isOwned 验证旧值。
 * Returns: 待执行的写入操作，或无变更。
 * Raises: 无法安全读取、配置冲突或并发更改。
 */
async function prepareMerge(directory, name, parents, key, value, isOwned) {
  const file = path.join(directory, name);
  let previous;
  try {
    const info = await lstat(file);
    if (info.isSymbolicLink() || !info.isFile() || info.nlink !== 1 || info.size > 1048576) throw new Error('Invalid configuration file');
    previous = await readFile(file, 'utf8');
  } catch (error) {
    if (error.code !== 'ENOENT') throw error;
  }
  let config = {};
  if (previous !== undefined) {
    const text = previous.replace(/^\uFEFF/, '');
    rejectDuplicateKeys(text);
    config = JSON.parse(text);
  }
  let target = config;
  for (const parent of parents) {
    if (!record(target)) throw new Error('Invalid configuration object');
    target = target[parent] ??= {};
  }
  if (!record(target)) throw new Error('Invalid configuration object');
  if (Object.hasOwn(target, key)) {
    if (JSON.stringify(target[key]) === JSON.stringify(value)) return;
    if (!isOwned(target[key])) throw new Error('Agent Dock configuration key exists with a different value');
  }
  target[key] = value;
  return async () => {
    const temporary = path.join(directory, '.agent-dock-' + randomUUID() + '.tmp');
    const handle = await open(temporary, 'wx');
    try {
      try {
        await handle.writeFile(JSON.stringify(config, null, 2) + '\n');
        await handle.sync();
      } finally {
        await handle.close();
      }
      if (previous === undefined) {
        await link(temporary, file);
      } else {
        if (await readFile(file, 'utf8') !== previous) throw new Error('Configuration changed');
        await rename(temporary, file);
      }
    } finally {
      await unlink(temporary).catch(error => { if (error.code !== 'ENOENT') throw error; });
    }
  };
}
