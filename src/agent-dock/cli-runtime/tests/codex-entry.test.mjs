import test from 'node:test';
import assert from 'node:assert/strict';
import { mkdtemp, mkdir, writeFile, rm } from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { probe } from '../clients/codex.mjs';

async function fixture(t, layout) {
  const root = await mkdtemp(path.join(os.tmpdir(), 'codex-entry-'));
  t.after(() => rm(root, { recursive: true, force: true }));
  for (const [name, value] of Object.entries(layout)) {
    await mkdir(path.dirname(path.join(root, name)), { recursive: true });
    await writeFile(path.join(root, name), value);
  }
  return root;
}
const native = 'vendor/x86_64-pc-windows-msvc/bin/codex.exe';
const runner = calls => async (exe, args, options) => {
  calls.push({ exe, args, options });
  return { code: 0, stdout: args[0] === '--version' ? 'codex-cli 0.157.1' : args[0] === 'resume' ? 'Usage: codex resume [OPTIONS] [SESSION_ID] [PROMPT]' : 'Commands: resume exec', stderr: '' };
};
for (const location of [`node_modules/@openai/codex/node_modules/@openai/codex-win32-x64/${native}`, `node_modules/@openai/codex/${native}`, `node_modules/@openai/codex/vendor/x86_64-pc-windows-msvc/codex/codex.exe`]) {
  test(`official shim resolves ${location}`, async t => {
    const root = await fixture(t, { 'codex.cmd': '@"%dp0%node_modules\\@openai\\codex\\bin\\codex.js" %*', [location]: '' });
    const calls = [];
    const configuredPath = path.join(root, 'codex.cmd');
    const result = await probe({ client: { kind: 'codex', configuredPath }, cwd: root }, { runProcess: runner(calls) });
    assert.equal(result.configuredPath, configuredPath);
    assert.equal(result.resolvedExecutable, path.join(root, location));
    assert.equal(result.capabilities.resumeExact, true);
    assert.equal(result.capabilities.identityEvents, false);
    assert.deepEqual(calls.map(x => x.args), [['--version'], ['--help'], ['resume', '--help']]);
    assert.ok(calls[1].options.timeoutMs <= calls[0].options.timeoutMs);
    assert.ok(calls[2].options.timeoutMs <= calls[1].options.timeoutMs);
    assert.equal(calls[0].options.cwd, root);
  });
}
test('reject arbitrary cmd and missing native', async t => {
  const root = await fixture(t, { 'bad.cmd': 'echo secret', 'codex.cmd': 'node_modules/@openai/codex/bin/codex.js' });
  for (const name of ['bad.cmd', 'codex.cmd']) await assert.rejects(probe({ client: { configuredPath: path.join(root, name) } }), { code: 'UnsupportedClientEntry' });
});
test('PATH ignores relative entries and cwd', async () => {
  await assert.rejects(probe({ client: {} }, { env: { PATH: '.' } }), { code: 'ClientNotFound' });
});
test('native probe rejects failures and unsupported versions safely', async t => {
  const root = await fixture(t, { 'codex.exe': '' });
  const request = { client: { configuredPath: path.join(root, 'codex.exe') } };
  for (const [runProcess, code] of [
    [async () => ({ code: 1, stderr: 'secret' }), 'ProbeFailed'],
    [async () => { throw Object.assign(new Error('secret'), { code: 'Timeout' }); }, 'Timeout'],
    [async () => ({ code: 0, stdout: 'unrecognized' }), 'ProbeFailed'],
  ]) await assert.rejects(probe(request, { runProcess }), e => e.code === code && !e.message.includes('secret'));
  const result = await probe(request, { runProcess: async (_exe, args) => ({ code: 0, stdout: args[0] === '--version' ? 'codex-cli 0.158.0' : 'resume SESSION_ID' }) });
  assert.equal(result.capabilities.resumeExact, true);
  assert.equal(result.capabilities.newSession, false);
  assert.equal(result.capabilities.listSessions, true);
});

test('shim read errors map to stable safe errors', async t => {
  const root = await fixture(t, { 'codex.cmd': 'node_modules/@openai/codex/bin/codex.js' });
  let readAttempted = false;
  await assert.rejects(probe({ client: { configuredPath: path.join(root, 'codex.cmd') } }, {
    readFile: async () => { readAttempted = true; throw Object.assign(new Error('secret path'), { code: 'EACCES' }); },
  }), e => e.code === 'UnsupportedClientEntry' && !e.message.includes('secret'));
  assert.equal(readAttempted, true);
});

test('probe records entry, version and the exact stage that times out', async t => {
  const root = await fixture(t, { 'codex.exe': '' });
  const messages = [];
  const log = Object.fromEntries(['debug', 'warn'].map(level => [level, (event, fields) => messages.push({level, event, ...fields})]));
  const request = { operation: 'probe', requestId: 'probe-fixture', client: { configuredPath: path.join(root, 'codex.exe') } };
  await assert.rejects(probe(request, { logger:log, runProcess:async (_exe, args) => {
    if(args[0] === '--version') return { code:0, stdout:'codex-cli 0.172.0' };
    throw Object.assign(new Error('PRIVATE_OUTPUT'), {code:'Timeout'});
  }}), {code:'Timeout'});
  assert.ok(messages.some(row=>row.event==='agent_probe_stage_complete'&&row.phase==='resolve-entry'&&row.ok));
  assert.ok(messages.some(row=>row.phase==='version'&&row.version==='0.172.0'));
  assert.equal(messages.at(-1).phase,'help');
  assert.equal(messages.at(-1).code,'Timeout');
  assert.ok(messages.every(row=>row.requestId==='probe-fixture'));
  assert.doesNotMatch(JSON.stringify(messages),/PRIVATE_OUTPUT|codex-entry-/);
});

