export function rejectDuplicateKeys(text) {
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
