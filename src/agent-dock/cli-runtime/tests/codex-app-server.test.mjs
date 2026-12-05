import assert from 'node:assert/strict';
import { once } from 'node:events';
import test from 'node:test';
import * as clientModule from '../clients/codex.mjs';

test('routes an approval request and split UTF-8 notification alongside a response', async t => {
  assert.equal(typeof clientModule.connectCodexAppServer, 'function');
  const script = `
    const lines = require('node:readline').createInterface({ input: process.stdin });
    lines.on('line', line => {
      const message = JSON.parse(line);
      if (message.method) {
        const notice = Buffer.from(JSON.stringify({ method: 'delta', params: { text: '记忆' } }) + '\\n');
        process.stdout.write(notice.subarray(0, 39));
        setImmediate(() => {
          process.stdout.write(notice.subarray(39));
          console.log(JSON.stringify({ id: message.id, method: 'approval', params: {} }));
        });
      } else {
        console.log(JSON.stringify({ id: message.id, result: { decision: message.result.decision } }));
      }
    });
  `;
  const client = clientModule.connectCodexAppServer(process.execPath, { args: ['-e', script] });
  t.after(() => client.close());
  const notice = once(client, 'notification');
  const approval = once(client, 'serverRequest');
  const result = client.request('turn/start', {});
  assert.deepEqual(await notice, [{ method: 'delta', params: { text: '记忆' } }]);
  const [request] = await approval;
  client.respond(request.id, { decision: 'decline' });
  assert.deepEqual(await result, { decision: 'decline' });
});

test('rejects pending requests when the child exits', async t => {
  assert.equal(typeof clientModule.connectCodexAppServer, 'function');
  const client = clientModule.connectCodexAppServer(process.execPath, { args: ['-e', 'process.exit(5)'] });
  t.after(() => client.close());
  await assert.rejects(client.request('thread/start', {}), { code: 'AppServerClosed' });
});

test('a timed-out send closes the connection instead of allowing a duplicate turn', async t => {
  const script = `
    require('node:readline').createInterface({ input: process.stdin }).on('line', line => {
      const { id, method } = JSON.parse(line);
      if (method === 'initialize') console.log(JSON.stringify({ id, result: {} }));
      if (method === 'thread/start') console.log(JSON.stringify({ id, result: { thread: { id: 'native-thread' } } }));
    });
  `;
  const chat = await clientModule.openCodexChat(process.execPath, { args: ['-e', script], timeoutMs: 500 });
  t.after(() => chat.close());
  const closed = once(chat, 'closed');
  await assert.rejects(chat.send('first'), { code: 'AppServerTimeout' });
  assert.equal((await Promise.race([closed, Promise.resolve(['still-open'])]))[0].code, 'AppServerTimeout');
  await assert.rejects(chat.send('retry'), { code: 'AppServerTimeout' });
});

test('opens, sends, interrupts, and resumes using the native thread ID', async t => {
  assert.equal(typeof clientModule.openCodexChat, 'function');
  const script = `
    const lines = require('node:readline').createInterface({ input: process.stdin });
    let initialized = false;
    lines.on('line', line => {
      const { id, method, params } = JSON.parse(line);
      const send = message => console.log(JSON.stringify(message));
      if (method === 'initialized') { initialized = true; return; }
      if (method === 'initialize') { send({ id, result: {} }); return; }
      if (!initialized) process.exit(1);
      if (method === 'thread/start' || method === 'thread/resume') {
        const thread = { id: params.threadId || 'native-thread', instructions: params.developerInstructions };
        send({ id, result: { thread } });
      }
      if (method === 'turn/start' && params.threadId === 'native-thread' && params.input[0].text === 'hello') {
        send({ id, result: { turn: { id: 'turn-one' } } });
      }
      if (method === 'turn/interrupt' && params.threadId === 'native-thread' && params.turnId === 'turn-one') {
        send({ id, result: {} });
        send({ method: 'turn/completed', params: { threadId: 'native-thread', turn: { id: 'turn-one' } } });
      }
    });
  `;
  const open = options => clientModule.openCodexChat(process.execPath, { args: ['-e', script], timeoutMs: 1000, ...options });
  const chat = await open({ developerInstructions: 'Project notes' });
  t.after(() => chat.close());
  assert.equal(chat.thread.instructions, 'Project notes');
  assert.equal((await chat.send('hello')).id, 'turn-one');
  await assert.rejects(chat.send('overlap'), { code: 'CodexTurnActive' });
  const finished = once(chat, 'notification');
  await chat.interrupt();
  assert.equal((await finished)[0].method, 'turn/completed');
  const restored = await open({ threadId: chat.thread.id, developerInstructions: 'skip at resume' });
  t.after(() => restored.close());
  assert.equal(restored.thread.id, 'native-thread');
  assert.equal(restored.thread.instructions, undefined);
});

test('sends changed memory once and records it only after Codex accepts the turn', async t => {
  const script = `
    const send = message => console.log(JSON.stringify(message));
    let turn = 0;
    require('node:readline').createInterface({ input: process.stdin }).on('line', line => {
      const { id, method, params } = JSON.parse(line);
      if (method === 'initialize') send({ id, result: {} });
      if (method === 'thread/start') send({ id, result: { thread: { id: 'native', instructions: params.developerInstructions } } });
      if (method !== 'turn/start') return;
      if (params.input.at(-1).text === 'rejected') {
        send({ id, error: { code: -32000 } });
        return;
      }
      const result = { id: 'turn-' + ++turn, input: params.input };
      send({ method: 'turn/completed', params: { threadId: 'native', turn: result } });
      send({ id, result: { turn: result } });
    });
  `;
  let snapshot = { personal_summary: '', project_summary: 'initial', notes: [] };
  const receipts = [];
  const chat = await clientModule.openCodexChat(process.execPath, {
    args: ['-e', script],
    memory: {
      read: async () => ({ enabled: true, opening: snapshot }),
      save: async (threadId, fingerprint) => receipts.push({ threadId, fingerprint }),
    },
  });
  t.after(() => chat.close());
  assert.match(chat.thread.instructions, /initial/);
  assert.equal(receipts.length, 1);
  assert.equal((await chat.send('unchanged')).input.length, 1);
  snapshot = { ...snapshot, project_summary: 'changed' };
  await assert.rejects(chat.send('rejected'), { code: 'AppServerRequestFailed' });
  assert.equal(receipts.length, 1);
  const accepted = await chat.send('retry');
  assert.match(accepted.input[0].text, /changed/);
  assert.equal(receipts.length, 2);
  assert.notEqual(receipts[0].fingerprint, receipts[1].fingerprint);
  assert.equal((await chat.send('unchanged')).input.length, 1);
});

test('binds the child before starting the thread so MCP inherits the correct channel', async t => {
  const script = `
    require('node:readline').createInterface({ input: process.stdin }).on('line', line => {
      const { id, method, params } = JSON.parse(line);
      if (method === 'initialize') console.log(JSON.stringify({ id, result: {} }));
      if (method === 'thread/start') console.log(JSON.stringify({ id, result: { thread: { id: 'native', channel: params.config?.channel } } }));
    });
  `;
  let boundPid;
  const chat = await clientModule.openCodexChat(process.execPath, {
    args: ['-e', script],
    bindProcess: async pid => {
      boundPid = pid;
      return { config: { channel: 'project-a' } };
    },
  });
  t.after(() => chat.close());
  assert.equal(boundPid, chat.pid);
  assert.equal(chat.thread.channel, 'project-a');
});

test('keeps the conversation usable when the memory endpoint is unavailable', async t => {
  const script = `
    require('node:readline').createInterface({ input: process.stdin }).on('line', line => {
      const { id, method, params } = JSON.parse(line);
      if (method === 'initialize') console.log(JSON.stringify({ id, result: {} }));
      if (method === 'thread/start') console.log(JSON.stringify({ id, result: { thread: { id: 'native', config: params.config } } }));
      if (method === 'turn/start') console.log(JSON.stringify({ id, result: { turn: { id: 'ready' } } }));
    });
  `;
  const chat = await clientModule.openCodexChat(process.execPath, {
    args: ['-e', script],
    bindProcess: async () => { throw new Error('memory unavailable'); },
    memory: {
      read: async () => { throw new Error('memory unavailable'); },
      save: async () => assert.fail('unavailable memory cannot be recorded'),
    },
  });
  t.after(() => chat.close());
  assert.deepEqual(chat.thread.config.mcp_servers.agent_dock_memory, { enabled: false });
  const status = once(chat, 'memoryStatus');
  assert.equal((await chat.send('continue')).id, 'ready');
  assert.deepEqual(await status, ['unavailable']);
});
