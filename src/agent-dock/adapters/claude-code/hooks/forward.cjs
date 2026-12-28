// 仅转发正式钩子，不读取 transcript_path、用户设置或认证。
const net = require('node:net');
const { randomUUID } = require('node:crypto');
const { TextDecoder } = require('node:util');
const { memoryContext, formatOpeningMessage } = require('../../common/memory-context.cjs');
const pipe = process.env.AGENT_DOCK_EVENT_PIPE;
if (!pipe || !/^\\\\\.\\pipe\\agent-dock-[a-zA-Z0-9-]+$/.test(pipe)) process.exit(0);
const chunks = [];
let inputBytes = 0;
process.stdin.on('data', chunk => {
  inputBytes += chunk.length;
  if (inputBytes > 1114112) process.exit(0);
  chunks.push(chunk);
});

// 检查已通过 JSON 语法解析的原始文本，保留对象每一级的重复键信息。
// Args: text: 合法 JSON 文本。 Returns: 无。 Raises: 重复键或嵌套过深。
function rejectDuplicateKeys(text) {
  let offset = 0;
  const whitespace = () => { while (/\s/.test(text[offset] ?? '') && offset < text.length) offset++; };
  const string = () => {
    const start = offset++;
    while (offset < text.length) {
      const char = text[offset++];
      if (char === '\\') offset++;
      else if (char === '"') return JSON.parse(text.slice(start, offset));
    }
    throw new Error('Invalid JSON string');
  };
  const value = depth => {
    if (depth > 128) throw new Error('JSON nesting limit');
    whitespace();
    if (text[offset] === '"') { string(); return; }
    if (text[offset] === '{') {
      offset++;
      const keys = new Set();
      whitespace();
      if (text[offset] === '}') { offset++; return; }
      for (;;) {
        whitespace();
        const key = string();
        if (keys.has(key)) throw new Error('Duplicate JSON key');
        keys.add(key);
        whitespace();
        offset++; // 合法 JSON 中此处为冒号。
        value(depth + 1);
        whitespace();
        if (text[offset++] === '}') return;
      }
    }
    if (text[offset] === '[') {
      offset++;
      whitespace();
      if (text[offset] === ']') { offset++; return; }
      for (;;) {
        value(depth + 1);
        whitespace();
        if (text[offset++] === ']') return;
      }
    }
    while (offset < text.length && !/[\s,}\]]/.test(text[offset])) offset++;
  };
  value(0);
}
process.stdin.on('end', () => {
  let event;
  try {
    const input = new TextDecoder('utf-8', { fatal: true }).decode(Buffer.concat(chunks));
    event = JSON.parse(input);
    rejectDuplicateKeys(input);
  } catch { return; }
  if (event === null || typeof event !== 'object' || Array.isArray(event)) return;
  const opening = event.hook_event_name === 'SessionStart';
  const prompt = event.hook_event_name === 'UserPromptSubmit';
  if ((!opening && !prompt && !['Stop','PostToolUse','SessionEnd'].includes(event.hook_event_name)) ||
      (prompt && typeof event.prompt !== 'string') ||
      typeof event.session_id !== 'string' || typeof event.cwd !== 'string') return;
  const frame = {
    protocol: 'agent-dock-claude-hook-v2',
    event_id: prompt && typeof event.turn_id === 'string' && /^[A-Za-z0-9_-]{1,128}$/.test(event.turn_id)
      ? event.turn_id : randomUUID(),
    event: {hook_event_name: event.hook_event_name, session_id: event.session_id, cwd: event.cwd}
  };
  // 正文只由已绑定文件的原生 UUID 记录采集，钩子只提供生命周期和路径。
  if (typeof event.transcript_path === 'string' && event.transcript_path.length <= 32768) frame.event.transcript_path = event.transcript_path;
  const deadline = Date.now() + (opening ? 6500 : prompt ? 2000 : 500);
  let finished = false;
  // 开场和提交前仅输出 Claude 协议上下文。
  // Args: 无。 Returns: 无。 Raises: 传输错误在边界内处理。
  const connect = () => {
    if (finished || Date.now() >= deadline) return;
    const socket = net.createConnection(pipe);
    let response = Buffer.alloc(0);
    const timer = setTimeout(() => { finished = true; socket.destroy(); }, Math.max(1, deadline - Date.now()));
    socket.on('error', () => {
      clearTimeout(timer);
      if (opening && !finished && Date.now() + 50 < deadline) setTimeout(connect, 50);
    });
    socket.on('close', () => clearTimeout(timer));
    socket.on('connect', () => socket.write(JSON.stringify(frame) + '\n'));
    socket.on('data', chunk => {
      response = Buffer.concat([response, chunk]);
      if (response.length > 1048576) { finished = true; socket.destroy(); return; }
      const newline = response.indexOf(10);
      if (newline < 0) return;
      finished = true;
      if (opening || prompt) {
        try {
          const reply = JSON.parse(new TextDecoder('utf-8', {fatal: true}).decode(response.subarray(0, newline)));
          const context = opening ? formatOpeningMessage(reply.opening) : promptContext(reply.prompt_context);
          if (context) {
            process.stdout.write(JSON.stringify({hookSpecificOutput: {hookEventName:event.hook_event_name, additionalContext:context}}));
          }
        } catch {}
      }
      socket.destroy();
    });
  };
  connect();
});

/** 拼接模型可见的提示。Args: value 为宿主本轮结果。Returns: 上下文或空值。Raises: 无。 */
function promptContext(value) {
  if (typeof value?.reminder !== 'string') return null;
  const data = typeof value.notice === 'string' ? value.notice : memoryContext(value);
  if (!value.receipt) return value.reminder;
  if (!data || typeof value.receipt !== 'string') return null;
  return [value.reminder, data,
    '仅确认已收到本轮记忆上下文，请调用 acknowledge_memory，参数为 ' + JSON.stringify({receipt:value.receipt})
  ].join('\n');
}
