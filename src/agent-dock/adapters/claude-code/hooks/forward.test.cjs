// 合成输入验证真实子进程、命名管道传输以及无配置时的不阻塞行为。
const { test } = require('node:test');
const assert = require('node:assert/strict');
const net = require('node:net');
const { spawn } = require('node:child_process');
const path = require('node:path');
const fixture = require('../fixtures/user-prompt-submit.json');
test('official hook forwards bounded payload without CLI identities', async () => {
  const pipe = '\\\\.\\pipe\\agent-dock-fixture-' + process.pid;
  const server = net.createServer();
  await new Promise(resolve => server.listen(pipe, resolve));
  try {
    const frame = new Promise(resolve => server.once('connection', socket => {
      let data = '';
      socket.setEncoding('utf8');
      socket.on('data', chunk => data += chunk);
      socket.on('end', () => resolve(JSON.parse(data)));
    }));
    const child = spawn(process.execPath, [path.join(__dirname, 'forward.cjs')], {
      env: { ...process.env, AGENT_DOCK_EVENT_PIPE: pipe }, stdio: ['pipe', 'pipe', 'pipe']
    });
    const exited = new Promise(resolve => child.once('exit', resolve));
    child.stdin.end(JSON.stringify({ ...fixture, extra: {
      array: [true, false, null, -1.5e3, { key: 'escaped " quote and \\ slash' }],
      repeatedAcrossObjects: [{ key: 1 }, { key: 2 }], empty: {}
    }}));
    const result = await frame;
    assert.equal(await exited, 0);
    assert.deepEqual(result, { protocol: 'agent-dock-claude-hook-v1', event: {
      hook_event_name: 'UserPromptSubmit', prompt: fixture.prompt
    }});
  } finally { server.close(); }
});
test('missing trusted receiver exits silently', async () => {
  const child = spawn(process.execPath, [path.join(__dirname, 'forward.cjs')], {
    env: { ...process.env, AGENT_DOCK_EVENT_PIPE: '' }, stdio: ['pipe', 'pipe', 'pipe']
  });
  let stdout = '';
  child.stdout.on('data', data => stdout += data);
  assert.equal(await new Promise(resolve => child.once('exit', resolve)), 0);
  assert.equal(stdout, '');
});

// 验证不可信输入在进入管道之前被静默拒绝。
// Args: 无。 Returns: 子进程断言结果。 Raises: 测试断言错误。
for (const [name, payload] of [
  ['null', 'null'],
  ['array', '[]'],
  ['duplicate event name', '{"hook_event_name":"PostToolUse","hook_event_name":"UserPromptSubmit","prompt":"synthetic"}'],
  ['nested duplicate keys', '{"hook_event_name":"UserPromptSubmit","prompt":"synthetic","extra":{"x":1,"x":2}}'],
  ['escaped duplicate keys', '{"hook_event_name":"UserPromptSubmit","prompt":"synthetic","extra":{"x":1,"\\u0078":2}}'],
  ['invalid UTF8', Buffer.concat([Buffer.from('{"hook_event_name":"UserPromptSubmit","prompt":"'), Buffer.from([0xff]), Buffer.from('"}')])],
  ['oversize', JSON.stringify({hook_event_name: 'UserPromptSubmit', prompt: 'x'.repeat(65537)})]
]) {
  test('rejects ' + name + ' silently', { timeout: 5000 }, async () => {
    const pipe = '\\\\.\\pipe\\agent-dock-invalid-' + process.pid + '-' + name.replace(/\W/g, '');
    let connections = 0;
    const server = net.createServer(socket => { connections++; socket.resume(); });
    await new Promise(resolve => server.listen(pipe, resolve));
    try {
      const child = spawn(process.execPath, [path.join(__dirname, 'forward.cjs')], {
        env: { ...process.env, AGENT_DOCK_EVENT_PIPE: pipe }, stdio: ['pipe', 'pipe', 'pipe']
      });
      let stdout = '', stderr = '';
      child.stdout.on('data', data => stdout += data);
      child.stderr.on('data', data => stderr += data);
      const exited = new Promise(resolve => child.once('close', resolve));
      child.stdin.on('error', () => {});
      child.stdin.end(payload);
      assert.equal(await exited, 0);
      assert.equal(stdout, '');
      assert.equal(stderr, '');
      assert.equal(connections, 0);
    } finally { server.close(); }
  });
}
