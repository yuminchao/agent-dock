import test from 'node:test';
import assert from 'node:assert/strict';
import { fileURLToPath } from 'node:url';
import { runProcess } from '../common/process.mjs';
const fixture = name => fileURLToPath(new URL(`./fixtures/${name}.mjs`, import.meta.url));
test('child receives literal arguments without shell expansion', async () => {
  const args = ['a"b', '中文 空格', '%PATH%', '`whoami`', '$(whoami)'];
  const result = await runProcess(process.execPath, [fixture('echo-argv'), ...args]);
  assert.equal(result.code, 0);
  assert.deepEqual(JSON.parse(result.stdout), args);
  assert.equal(result.stderr, '');
});
test('timeout terminates child and reports timeout', async () => {
  await assert.rejects(runProcess(process.execPath, [fixture('wait')], { timeoutMs: 100 }), { code: 'Timeout' });
});
test('cancellation terminates child', async () => {
  const controller = new AbortController();
  const pending = runProcess(process.execPath, [fixture('wait')], { signal: controller.signal });
  controller.abort();
  await assert.rejects(pending, { code: 'Cancelled' });
});
test('stderr remains separate from protocol stdout', async () => {
  const result = await runProcess(process.execPath, [fixture('output')]);
  assert.equal(result.stdout, 'o');
  assert.equal(result.stderr, 'diagnostic');
});
test('output limit terminates child and fails instead of truncating', async () => {
  await assert.rejects(runProcess(process.execPath, [fixture('output'), '4096'], { maxBytes: 16 }), { code: 'OutputLimitExceeded' });
});
test('launch failure rejects without waiting for deadline', async () => {
  await assert.rejects(runProcess('Z:/nonexistent/agent-dock-test.exe', [], { timeoutMs: 5000 }), { code: 'ENOENT' });
});
