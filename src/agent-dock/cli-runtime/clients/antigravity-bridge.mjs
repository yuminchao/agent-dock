import net from 'node:net';
import { spawn } from 'node:child_process';
import { randomUUID } from 'node:crypto';
import path from 'node:path';
import { mode } from './memory-mode.mjs';

export const memoryMode = mode(true, true, false, false);
import { formatOpeningMessage } from '../../adapters/common/memory-context.cjs';
import { rejectDuplicateKeys } from '../common/strict-json.mjs';
import { logger } from '../common/logging.mjs';

const limit = 1048576;
const pipePattern = /^\\\\\.\\pipe\\agent-dock-[a-zA-Z0-9-]+$/;
const REMINDER_TEXT = 'Agent Dock 记忆自检提醒：若本轮或近期已定位 Bug 根因、验证踩坑方案、确认项目规则/决策或收到用户纠正，交付前请先调用 edit_memory 新增或更新对应项目主题（notes/*.md）。';

/** 单次读取 Hook 载荷，向宿主发送最小会话元数据。
 * Args: 无，使用当前进程环境与标准输入。
 * Returns: 可供 agy 注入的 JSON 对象。
 * Raises: 输入或宿主传输错误。
 */
async function hook() {
  const pipe = process.env.AGENT_DOCK_EVENT_PIPE;
  if (!pipePattern.test(pipe ?? '')) return {};
  const chunks = [];
  let size = 0;
  for await (const chunk of process.stdin) {
    size += chunk.length;
    if (size > limit) return {};
    chunks.push(chunk);
  }
  const text = new TextDecoder('utf-8', { fatal: true }).decode(Buffer.concat(chunks));
  rejectDuplicateKeys(text);
  const { hookEventName, conversationId, cwd } = JSON.parse(text);
  if (!['SessionStart', 'PreInvocation'].includes(hookEventName) || typeof conversationId !== 'string' ||
      typeof cwd !== 'string' || conversationId.length > 36 || cwd.length > 32768) return {};
  const frame = { protocol: 'agent-dock-antigravity-hook-v1', event_id: randomUUID(),
    event: { hookEventName, conversationId, cwd } };
  const response = await requestOpening(pipe, frame);
  if (memoryMode !== 'opening') return {};
  if (response.unchanged) {
    if (response.reminder === true) {
      return { injectSteps: [{ systemMessage: { systemMessage: REMINDER_TEXT } }] };
    }
    return {};
  }
  const context = formatOpeningMessage(response.opening);
  if (!context) return {};
  return { injectSteps: [{ systemMessage: { systemMessage: context } }] };
}

/** 在启动竞争期间等待当前会话的受信任宿主管道。
 * Args: pipe 为启动计划中的管道，frame 为固定格式元数据。
 * Returns: 宿主开场结果。
 * Raises: 管道、超时或响应无效。
 */
async function requestOpening(pipe, frame) {
  const deadline = Date.now() + 5500;
  while (true) {
    try {
      return await new Promise((resolve, reject) => {
        const socket = net.createConnection(pipe);
        let body = Buffer.alloc(0);
        socket.setTimeout(Math.max(1, deadline - Date.now()), () => socket.destroy(new Error('Timeout')));
        socket.on('error', reject);
        socket.on('close', () => reject(new Error('Closed')));
        socket.once('connect', () => socket.write(JSON.stringify(frame) + '\n'));
        socket.on('data', chunk => {
          if (body.length + chunk.length > limit) return socket.destroy(new Error('Response too large'));
          body = Buffer.concat([body, chunk]);
          const end = body.indexOf(10);
          if (end !== -1) {
            try { resolve(JSON.parse(body.subarray(0, end).toString('utf8'))); }
            catch (error) { reject(error); }
            socket.destroy();
          }
        });
      });
    } catch (error) {
      if (error.code !== 'ENOENT' || Date.now() >= deadline) throw error;
      await new Promise(resolve => setTimeout(resolve, 50));
    }
  }
}

/** 转交 MCP 标准输入输出，桥接参数只来自宿主启动计划。
 * Args: 无。Returns: 退出码。Raises: 参数或启动错误。
 */
async function runMcp() {
  const executable = process.env.AGENT_DOCK_AGY_MCP_EXE;
  const input = process.env.AGENT_DOCK_AGY_MCP_ARGS;
  if (!executable || !path.isAbsolute(executable) || !input) {
    logger.warn('antigravity_mcp_env_missing', { hasExe: !!executable, hasArgs: !!input });
    return 0;
  }
  const args = JSON.parse(input);
  if (!Array.isArray(args) || args.length !== 6 || !args.every(arg => typeof arg === 'string') ||
      args[0] !== '--pipe' || !pipePattern.test(args[1]) || args[2] !== '--host-pid' ||
      !/^[1-9]\d{0,9}$/.test(args[3]) || args[4] !== '--audit-context') {
    logger.warn('antigravity_mcp_args_invalid');
    return 1;
  }
  return new Promise((resolve, reject) => {
    const child = spawn(executable, args, { stdio: 'inherit', windowsHide: true });
    child.once('error', reject);
    child.once('close', code => resolve(code ?? 1));
  });
}

if (process.argv[2] === 'hook') {
  process.stdout.write(JSON.stringify(await hook().catch(() => ({}))));
} else if (process.argv[2] === 'mcp') {
  process.exitCode = await runMcp().catch(() => 1);
}
