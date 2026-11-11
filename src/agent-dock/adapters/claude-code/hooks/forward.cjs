// 仅转发正式钩子，不读取 transcript_path、用户设置或认证。
const net = require('node:net');
const { TextDecoder } = require('node:util');
const pipe = process.env.AGENT_DOCK_EVENT_PIPE;
if (!pipe || !/^\\\\\.\\pipe\\agent-dock-[a-zA-Z0-9-]+$/.test(pipe)) process.exit(0);
const chunks = [];
let inputBytes = 0;
process.stdin.on('data', chunk => {
  inputBytes += chunk.length;
  if (inputBytes > 65536) process.exit(0);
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
  if (event.hook_event_name !== 'UserPromptSubmit' || typeof event.prompt !== 'string') return;
  const socket = net.createConnection(pipe);
  const timer = setTimeout(() => socket.destroy(), 500);
  socket.on('error', () => {});
  socket.on('close', () => clearTimeout(timer));
  socket.on('connect', () => socket.end(JSON.stringify({
    protocol: 'agent-dock-claude-hook-v1',
    event: { hook_event_name: event.hook_event_name, prompt: event.prompt }
  }) + '\n'));
});
