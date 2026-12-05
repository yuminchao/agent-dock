import assert from 'node:assert/strict';
import { once } from 'node:events';
import { PassThrough } from 'node:stream';
import test from 'node:test';
import { EventEmitter } from 'node:events';
import { createRequire } from 'node:module';

test('serves a native host session and streams events alongside command replies', async () => {
  const load = createRequire(import.meta.url);
  assert.doesNotThrow(() => load.resolve('../codex-chat-driver.mjs'));
  const { serveCodexChat } = await import('../codex-chat-driver.mjs');
  const input = new PassThrough();
  const output = new PassThrough();
  const server = new EventEmitter();
  server.thread = { id: 'thread-one', turns: [{ items: [
    { type: 'userMessage', content: [{ type: 'text', text: '以下 Agent Dock 记忆快照为参考资料。\nprivate reference' }, { type: 'text', text: 'earlier prompt' }] },
    { type: 'agentMessage', text: 'earlier reply' },
    { type: 'commandExecution', command: 'internal command' },
  ] }] };
  server.close = () => server.emit('closed', { code: 'AppServerClosed' });
  server.send = async text => {
    server.emit('notification', { method: 'item/agentMessage/delta', params: { delta: text } });
    return { id: 'turn-one' };
  };
  const running = serveCodexChat(input, output, async () => server);
  const frames = [];
  output.on('data', chunk => frames.push(JSON.parse(chunk)));
  const nextReply = async id => {
    while (!frames.some(frame => frame.id === id)) await once(output, 'data');
    return frames.find(frame => frame.id === id);
  };
  input.write(JSON.stringify({ id: 1, method: 'open', params: { configuredPath: '', cwd: process.cwd() } }) + '\n');
  assert.deepEqual((await nextReply(1)).result.thread, { id: 'thread-one', history: [
    { role: 'user', text: 'earlier prompt' },
    { role: 'assistant', text: 'earlier reply' },
  ] });
  input.write(JSON.stringify({ id: 2, method: 'send', params: { text: '你好' } }) + '\n');
  assert.equal((await nextReply(2)).result.id, 'turn-one');
  assert.equal(frames.find(frame => frame.event === 'notification').payload.params.delta, '你好');
  input.end();
  await running;
});

test('obtains process binding and workspace memory from the native host before opening', async () => {
  const { serveCodexChat } = await import('../codex-chat-driver.mjs');
  const input = new PassThrough();
  const output = new PassThrough();
  const send = frame => input.write(JSON.stringify(frame) + '\n');
  const methods = [];
  const finished = new Promise(resolve => {
    output.on('data', chunk => {
      const frame = JSON.parse(chunk);
      if (frame.id === 1) { resolve(frame); return; }
      if (frame.event !== 'hostRequest') return;
      const { id, method, params } = frame.payload;
      methods.push({ method, params });
      const result = method === 'bindProcess' ? { config: { memory: true } } : { enabled: false };
      send({ id: 10 + id, method: 'hostReply', params: { id, result } });
    });
  });
  const running = serveCodexChat(input, output, async options => {
    assert.deepEqual(await options.bindProcess(720), { config: { memory: true } });
    assert.deepEqual(await options.memory.read(), { enabled: false });
    await options.memory.save('native', 'disabled');
    return Object.assign(new EventEmitter(), { thread: { id: 'native' }, close() {} });
  });
  send({ id: 1, method: 'open', params: { configuredPath: '', cwd: process.cwd(), hostIntegration: true } });
  const reply = await finished;
  input.end();
  await running;
  assert.equal(reply.result?.thread.id, 'native');
  assert.deepEqual(methods, [
    { method: 'bindProcess', params: { pid: 720 } },
    { method: 'readMemory', params: {} },
    { method: 'saveMemory', params: { threadId: 'native', fingerprint: 'disabled' } },
  ]);
});
