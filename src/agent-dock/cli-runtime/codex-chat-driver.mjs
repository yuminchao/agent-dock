import { pathToFileURL } from 'node:url';
import { TextDecoder } from 'node:util';
import { openCodexChat, probe } from './clients/codex.mjs';
import { rejectDuplicateKeys } from './common/strict-json.mjs';
import { MAX_PROTOCOL_BYTES } from './protocol.mjs';

const failure = code => Object.assign(new Error(code), { code });

/** 从 Codex 线程提取有限的用户与助手文字。
 * Args: thread 为 App Server 的线程应答。
 * Returns: 最近的可见消息，跳过宿主注入的记忆与工具记录。
 * Raises: 无。
 */
function visibleThread(thread) {
  const history = [];
  let remaining = 64 * 1024;
  for (const turn of (thread.turns ?? []).slice(-100).reverse()) {
    for (const item of (turn.items ?? []).slice().reverse()) {
      let text;
      let role;
      if (item.type === 'agentMessage') {
        role = 'assistant';
        text = item.text;
      } else if (item.type === 'userMessage') {
        role = 'user';
        const parts = (item.content ?? []).filter(part => part.type === 'text' && typeof part.text === 'string');
        text = parts.filter((part, index) => index === parts.length - 1 ||
          !/^(以下 Agent Dock 记忆快照为参考资料。|Agent Dock 记忆已关闭。|当前 Agent Dock 记忆快照没有可注入内容。)/u.test(part.text))
          .map(part => part.text).join('\n');
      }
      if (typeof text !== 'string' || !text) continue;
      if (history.length === 100 || remaining === 0) return { id: thread.id, history: history.reverse() };
      const bounded = text.length > remaining ? '…' + text.slice(text.length - remaining + 1) : text;
      remaining -= bounded.length;
      history.push({ role, text: bounded });
    }
  }
  return { id: thread.id, history: history.reverse() };
}

/** 启动选定的本机 Codex。
 * Args: options 为原生宿主选定的路径、项目和线程。
 * Returns: 与独立 App Server 进程绑定的会话。
 * Raises: CLI 探测或线程启动失败。
 */
async function open(options) {
  const { configuredPath, cwd, threadId, developerInstructions, bindProcess, memory } = options;
  const { resolvedExecutable } = await probe({ client: { configuredPath }, cwd });
  return openCodexChat(resolvedExecutable, { cwd, threadId, developerInstructions, bindProcess, memory });
}

/** 在私有标准输入输出上为一个原生会话提供命令和事件。
 * Args: input/output 为宿主管道；openChat 为进程启动入口。
 * Returns: 输入关闭且已发出的命令结清时完成。
 * Raises: 输入或输出流错误。
 */
export async function serveCodexChat(input, output, openChat = open) {
  const decoder = new TextDecoder('utf-8', { fatal: true });
  const commands = new Map();
  const hostRequests = new Map();
  let nextHostId = 0;
  let chat;
  let opening = false;
  let closing = false;
  let parts = [];
  let bytes = 0;
  const write = value => output.write(JSON.stringify(value) + '\n');

  /** 请求原生宿主提供已绑定会话的数据。
   * Args: method 和 params 为宿主操作及参数。
   * Returns: 本次请求对应的宿主应答。
   * Raises: 连接关闭、超时或宿主拒绝。
   */
  function requestHost(method, params) {
    if (closing) return Promise.reject(failure('AppServerClosed'));
    const id = ++nextHostId;
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        hostRequests.delete(id);
        reject(failure('ChatHostTimeout'));
      }, 6500);
      hostRequests.set(id, { timer, resolve, reject });
      write({ event: 'hostRequest', payload: { id, method, params } });
    });
  }

  async function execute(method, params) {
    if (method === 'hostReply') {
      const pending = hostRequests.get(params.id);
      if (!pending) throw failure('UnknownChatHostRequest');
      hostRequests.delete(params.id);
      clearTimeout(pending.timer);
      if (params.error || !Object.hasOwn(params, 'result')) pending.reject(failure('ChatHostRejected'));
      else pending.resolve(params.result);
      return;
    }
    if (method === 'open') {
      if (opening || chat) throw failure('CodexChatAlreadyOpen');
      if (typeof params.configuredPath !== 'string' || typeof params.cwd !== 'string' || !params.cwd ||
          (params.threadId !== undefined && typeof params.threadId !== 'string') ||
          (params.developerInstructions !== undefined && typeof params.developerInstructions !== 'string') ||
          (params.hostIntegration !== undefined && typeof params.hostIntegration !== 'boolean') ||
          (params.fingerprint !== undefined && !/^(disabled|[0-9a-f]{64})$/.test(params.fingerprint))) {
        throw failure('InvalidChatCommand');
      }
      opening = true;
      try {
        const integration = params.hostIntegration ? {
          bindProcess: pid => requestHost('bindProcess', { pid }),
          memory: {
            fingerprint: params.fingerprint,
            read: () => requestHost('readMemory', {}),
            save: (threadId, fingerprint) => requestHost('saveMemory', { threadId, fingerprint }),
          },
        } : {};
        const opened = await openChat({ ...params, ...integration });
        if (closing) {
          opened.close();
          throw failure('AppServerClosed');
        }
        chat = opened;
        for (const event of ['notification', 'serverRequest', 'memoryStatus']) {
          chat.on(event, payload => {
            if (!closing) write({ event, payload });
          });
        }
        chat.once('closed', error => {
          if (!closing) write({ event: 'closed', payload: { code: error.code } });
        });
        return { thread: visibleThread(chat.thread), pid: chat.pid };
      } finally {
        opening = false;
      }
    }
    if (!chat) throw failure('CodexChatNotOpen');
    switch (method) {
      case 'send':
        if (typeof params.text !== 'string' || !params.text.trim() ||
            (params.reference !== undefined && typeof params.reference !== 'string')) throw failure('InvalidChatCommand');
        return chat.send(params.text, params.reference);
      case 'interrupt':
        return chat.interrupt();
      case 'respond':
        return chat.respond(params.requestId, params.result);
      case 'reject':
        return chat.reject(params.requestId);
      case 'close':
        return chat.close();
      default:
        throw failure('InvalidChatCommand');
    }
  }

  function receive(line) {
    rejectDuplicateKeys(line);
    const command = JSON.parse(line);
    if (!Number.isSafeInteger(command?.id) || commands.has(command.id) ||
        typeof command.method !== 'string' || !command.params ||
        typeof command.params !== 'object' || Array.isArray(command.params)) throw failure('InvalidChatCommand');
    if (commands.size >= 32) throw failure('ChatCommandLimitExceeded');
    const { id, method, params } = command;
    const pending = execute(method, params).then(
      result => { if (!closing) write({ id, result: result ?? null }); },
      error => { if (!closing) write({ id, error: { code: error.code ?? 'CodexChatFailed' } }); },
    ).finally(() => commands.delete(id));
    commands.set(id, pending);
  }

  try {
    for await (const chunk of input) {
      for (let offset = 0; offset < chunk.length;) {
        const newline = chunk.indexOf(10, offset);
        const end = newline < 0 ? chunk.length : newline;
        bytes += end - offset;
        if (bytes > MAX_PROTOCOL_BYTES) throw failure('InputLimitExceeded');
        parts.push(chunk.subarray(offset, end));
        if (newline < 0) break;
        receive(decoder.decode(Buffer.concat(parts, bytes)));
        parts = [];
        bytes = 0;
        offset = end + 1;
      }
    }
  } finally {
    closing = true;
    for (const pending of hostRequests.values()) {
      clearTimeout(pending.timer);
      pending.reject(failure('AppServerClosed'));
    }
    hostRequests.clear();
    chat?.close();
    await Promise.allSettled(commands.values());
  }
}

if (process.argv[1] && pathToFileURL(process.argv[1]).href === import.meta.url) {
  await serveCodexChat(process.stdin, process.stdout).catch(() => { process.exitCode = 1; });
}
