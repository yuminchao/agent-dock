import { spawn } from 'node:child_process';
import { EventEmitter } from 'node:events';
import { TextDecoder } from 'node:util';
import { rejectDuplicateKeys } from '../common/strict-json.mjs';

const maxFrameBytes = 16 * 1024 * 1024;
const failure = code => Object.assign(new Error(code), { code });

/** 连接一个会话独占的 Codex App Server。
 * Args: executable 为已探测的原生入口；options 指定工作目录、环境增量、超时和启动参数。
 * Returns: 可发请求、接收通知及服务端请求的连接，close 释放该连接。
 * Raises: 进程、协议或超时错误通过待处理请求与 closed 事件报告。
 */
export function connectCodexAppServer(executable, {
  cwd, env, timeoutMs = 15000, args = ['app-server', '--listen', 'stdio://'],
} = {}) {
  const child = spawn(executable, args, {
    cwd, env: { ...process.env, ...env }, shell: false, windowsHide: true,
    stdio: ['pipe', 'pipe', 'pipe'],
  });
  const events = new EventEmitter();
  const pending = new Map();
  const decoder = new TextDecoder('utf-8', { fatal: true });
  let parts = [];
  let frameBytes = 0;
  let nextId = 0;
  let closed;

  function close(error = failure('AppServerClosed')) {
    if (closed) return;
    closed = error;
    child.kill();
    for (const request of pending.values()) {
      clearTimeout(request.timer);
      request.reject(error);
    }
    pending.clear();
    events.emit('closed', error);
  }

  function write(message) {
    if (closed) throw closed;
    child.stdin.write(JSON.stringify(message) + '\n');
  }

  function receive(message) {
    if (!message || typeof message !== 'object' || Array.isArray(message)) {
      close(failure('AppServerProtocolError'));
      return;
    }
    if (typeof message.method === 'string') {
      events.emit(Object.hasOwn(message, 'id') ? 'serverRequest' : 'notification', message);
      return;
    }
    const request = pending.get(message.id);
    if (!request) return;
    pending.delete(message.id);
    clearTimeout(request.timer);
    if (message.error) {
      request.reject(Object.assign(failure('AppServerRequestFailed'), { rpcCode: message.error.code }));
    } else if (Object.hasOwn(message, 'result')) {
      request.resolve(message.result);
    } else {
      request.reject(failure('AppServerProtocolError'));
      close(failure('AppServerProtocolError'));
    }
  }

  child.stdout.on('data', chunk => {
    for (let offset = 0; offset < chunk.length && !closed;) {
      const newline = chunk.indexOf(10, offset);
      const end = newline < 0 ? chunk.length : newline;
      frameBytes += end - offset;
      if (frameBytes > maxFrameBytes) {
        close(failure('AppServerFrameTooLarge'));
        return;
      }
      parts.push(chunk.subarray(offset, end));
      if (newline < 0) return;
      let message;
      try {
        const line = decoder.decode(Buffer.concat(parts, frameBytes));
        rejectDuplicateKeys(line);
        message = JSON.parse(line);
      } catch {
        close(failure('AppServerProtocolError'));
        return;
      }
      parts = [];
      frameBytes = 0;
      offset = end + 1;
      receive(message);
    }
  });
  child.stderr.resume();
  child.once('error', () => close(failure('AppServerLaunchFailed')));
  child.stdin.once('error', error => {
    // EPIPE can arrive before the child exit event.
    close(failure(error.code === 'EPIPE' ? 'AppServerClosed' : 'AppServerWriteFailed'));
  });
  child.once('close', () => close());

  return Object.assign(events, {
    pid: child.pid,
    close,
    notify: (method, params) => write({ method, params }),
    respond: (id, result) => write({ id, result }),
    reject: (id, error) => write({ id, error }),
    request(method, params) {
      return new Promise((resolve, reject) => {
        if (closed) {
          reject(closed);
          return;
        }
        const id = ++nextId;
        const timer = setTimeout(() => {
          pending.delete(id);
          reject(failure('AppServerTimeout'));
        }, timeoutMs);
        pending.set(id, { resolve, reject, timer });
        try {
          write({ id, method, params });
        } catch (error) {
          clearTimeout(timer);
          pending.delete(id);
          reject(error);
        }
      });
    },
  });
}
