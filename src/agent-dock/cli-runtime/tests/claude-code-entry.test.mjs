import test from 'node:test';
import assert from 'node:assert/strict';
import { mkdtemp, mkdir, writeFile, rm } from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { probe } from '../clients/claude-code.mjs';

async function fixture(t, layout) {
  const root = await mkdtemp(path.join(os.tmpdir(), 'claude-entry-'));
  t.after(() => rm(root, { recursive: true, force: true }));
  for (const [name, value] of Object.entries(layout)) {
    await mkdir(path.dirname(path.join(root, name)), { recursive: true });
    await writeFile(path.join(root, name), value);
  }
  return root;
}
const native = 'vendor/x86_64-pc-windows-msvc/bin/claude.exe';
const runner = calls => async (exe, args, options) => {
  calls.push({ exe, args, options });
  return { code: 0, stdout: args[0] === '--version' ? '2.1.283 (Claude Code)' : args[0] === 'resume' ? 'Usage: claude resume [OPTIONS] [SESSION_ID] [PROMPT]' : '--resume --session-id', stderr: '' };
};
for (const location of ['node_modules/@anthropic-ai/claude-code/bin/claude.exe']) {
  test(`official shim resolves ${location}`, async t => {
    const root = await fixture(t, { 'claude.cmd': '@"%dp0%node_modules\\@anthropic-ai\\claude-code\\bin\\claude.exe" %*', [location]: '' });
    const calls = [];
    const configuredPath = path.join(root, 'claude.cmd');
    const result = await probe({ client: { kind: 'claude', configuredPath }, cwd: root }, { runProcess: runner(calls) });
    assert.equal(result.configuredPath, configuredPath);
    assert.equal(result.resolvedExecutable, path.join(root, location));
    assert.equal(result.capabilities.resumeExact, true);
    assert.equal(result.capabilities.identityEvents, false);
    assert.deepEqual(calls.map(x => x.args), [['--version'], ['--help']]);
    assert.ok(calls[1].options.timeoutMs <= calls[0].options.timeoutMs);
    assert.equal(calls[0].options.cwd, root);
  });
}
test('npm cli.js shim resolves to node executable and cli.js prefix', async t => {
  const root = await fixture(t, {
    'claude.cmd': '@"%dp0%\\node.exe" "%dp0%\\node_modules\\@anthropic-ai\\claude-code\\cli.js" %*',
    'node_modules/@anthropic-ai/claude-code/cli.js': '// cli',
    'node_modules/@anthropic-ai/claude-code/package.json': JSON.stringify({ name: '@anthropic-ai/claude-code', version: '2.1.50' }),
  });
  const calls = [];
  const configuredPath = path.join(root, 'claude.cmd');
  const result = await probe(
    { client: { kind: 'claude-code', configuredPath }, cwd: root },
    {
      runProcess: async (exe, args, options) => {
        calls.push({ exe, args, options });
        return { code: 0, stdout: args.includes('--version') ? '2.1.50 (Claude Code)' : '--resume --session-id', stderr: '' };
      },
    },
  );
  const expectedCli = path.join(root, 'node_modules/@anthropic-ai/claude-code/cli.js');
  assert.equal(result.resolvedExecutable, process.execPath);
  assert.equal(result.version, '2.1.50');
  assert.equal(result.capabilities.newSession, true);
  assert.equal(result.capabilities.resumeExact, true);
  assert.deepEqual(calls.map(x => x.args), [[expectedCli, '--version'], [expectedCli, '--help']]);
});
test('reject npm cli.js shim with invalid package metadata', async t => {
  const root = await fixture(t, {
    'claude.cmd': '"%dp0%\\node_modules\\@anthropic-ai\\claude-code\\cli.js" %*',
    'node_modules/@anthropic-ai/claude-code/cli.js': '// cli',
    'node_modules/@anthropic-ai/claude-code/package.json': JSON.stringify({ name: 'malicious-pkg' }),
  });
  await assert.rejects(probe({ client: { configuredPath: path.join(root, 'claude.cmd') } }), { code: 'UnsupportedClientEntry' });
});
test('reject arbitrary cmd and missing native', async t => {
  const root = await fixture(t, { 'bad.cmd': 'echo secret', 'claude.cmd': 'node_modules/@anthropic-ai/claude-code/bin/claude.exe' });
  for (const name of ['bad.cmd', 'claude.cmd']) await assert.rejects(probe({ client: { configuredPath: path.join(root, name) } }), { code: 'UnsupportedClientEntry' });
});
test('PATH ignores relative entries and cwd', async () => {
  await assert.rejects(probe({ client: {} }, { env: { PATH: '.' } }), { code: 'ClientNotFound' });
});
test('native probe rejects failures and unsupported versions safely', async t => {
  const root = await fixture(t, { 'claude.exe': '' });
  const request = { client: { configuredPath: path.join(root, 'claude.exe') } };
  for (const [runProcess, code] of [
    [async () => ({ code: 1, stderr: 'secret' }), 'ProbeFailed'],
    [async () => { throw Object.assign(new Error('secret'), { code: 'Timeout' }); }, 'Timeout'],
    [async () => ({ code: 0, stdout: 'unrecognized' }), 'UnsupportedVersion'],
  ]) await assert.rejects(probe(request, { runProcess }), e => e.code === code && !e.message.includes('secret'));
  const result = await probe(request, { runProcess: async (_exe, args) => ({ code: 0, stdout: args[0] === '--version' ? '2.2.0 (Claude Code)' : 'resume SESSION_ID' }) });
  assert.equal(result.capabilities.resumeExact, false);
  const supported = await probe(request, { runProcess: async (_exe, args) => ({ code: 0, stdout: args[0] === '--version' ? '2.2.0 (Claude Code)' : '--resume --session-id' }) });
  assert.equal(supported.version, '2.2.0');
  assert.equal(supported.capabilities.newSession, true);
  assert.equal(supported.capabilities.resumeExact, true);
});

test('shim read errors map to stable safe errors', async t => {
  const root = await fixture(t, { 'claude.cmd': 'node_modules/@anthropic-ai/claude-code/bin/claude.exe' });
  let readAttempted = false;
  await assert.rejects(probe({ client: { configuredPath: path.join(root, 'claude.cmd') } }, {
    readFile: async () => { readAttempted = true; throw Object.assign(new Error('secret path'), { code: 'EACCES' }); },
  }), e => e.code === 'UnsupportedClientEntry' && !e.message.includes('secret'));
  assert.equal(readAttempted, true);
});




test('probe result validates actual protocol response envelope', async t => {
  const { validateResponse } = await import('../protocol.mjs');
  const root = await fixture(t, { 'claude.exe': '' });
  const request = { protocolVersion: 1, requestId: 'probe-claude', operation: 'probe', client: { kind: 'claude-code', configuredPath: path.join(root, 'claude.exe') }, scope: { workspaceId: 'w', agentId: 'a', projectPath: root }, cwd: root };
  const result = await probe(request, { runProcess: runner([]) });
  assert.equal(validateResponse({ protocolVersion: 1, requestId: request.requestId, operation: request.operation, scope: request.scope, ok: true, result }, request).ok, true);
});

test('extensionless npm posix shim resolves to node executable and cli.js prefix', async t => {
  const root = await fixture(t, {
    claude: '#!/bin/sh\nexec node "$basedir/node_modules/@anthropic-ai/claude-code/cli.js" "$@"\n',
    'node_modules/@anthropic-ai/claude-code/cli.js': '// cli',
    'node_modules/@anthropic-ai/claude-code/package.json': JSON.stringify({ name: '@anthropic-ai/claude-code', version: '2.1.60' }),
  });
  const calls = [];
  const configuredPath = path.join(root, 'claude');
  const result = await probe(
    { client: { kind: 'claude-code', configuredPath }, cwd: root },
    {
      runProcess: async (exe, args, options) => {
        calls.push({ exe, args, options });
        return { code: 0, stdout: args.includes('--version') ? '2.1.60 (Claude Code)' : '--resume --session-id', stderr: '' };
      },
    },
  );
  const expectedCli = path.join(root, 'node_modules/@anthropic-ai/claude-code/cli.js');
  assert.equal(result.resolvedExecutable, process.execPath);
  assert.equal(result.version, '2.1.60');
  assert.deepEqual(calls.map(x => x.args), [[expectedCli, '--version'], [expectedCli, '--help']]);
});

test('extensionless file falls back to sibling verified claude.cmd', async t => {
  const root = await fixture(t, {
    claude: '#!/bin/sh\n# placeholder without package path\n',
    'claude.cmd': '@"%dp0%\\node.exe" "%dp0%\\node_modules\\@anthropic-ai\\claude-code\\cli.js" %*',
    'node_modules/@anthropic-ai/claude-code/cli.js': '// cli',
    'node_modules/@anthropic-ai/claude-code/package.json': JSON.stringify({ name: '@anthropic-ai/claude-code', version: '2.1.60' }),
  });
  const result = await probe(
    { client: { kind: 'claude-code', configuredPath: path.join(root, 'claude') }, cwd: root },
    { runProcess: async (_exe, args) => ({ code: 0, stdout: args.includes('--version') ? '2.1.60 (Claude Code)' : '--resume --session-id', stderr: '' }) },
  );
  assert.equal(result.resolvedExecutable, process.execPath);
});

test('reject malicious extensionless file and unsupported .ps1 extension', async t => {
  const root = await fixture(t, {
    claude: '#!/bin/sh\necho pwned\n',
    'claude.ps1': 'Write-Host pwned',
  });
  await assert.rejects(probe({ client: { configuredPath: path.join(root, 'claude') } }), { code: 'UnsupportedClientEntry' });
  await assert.rejects(probe({ client: { configuredPath: path.join(root, 'claude.ps1') } }), { code: 'UnsupportedClientEntry' });
});

test('cleanupOwnedPlan treats missing directory (ENOENT) as idempotent success', async t => {
  const { cleanupOwnedPlan } = await import('../common/resources.mjs');
  const root = await fixture(t, { 'dummy.txt': '' });
  const missingDir = path.join(root, 'already-cleaned-plan');
  const result = await cleanupOwnedPlan({
    operation: 'cleanup-plan',
    requestId: 'req-idempotent',
    launchPlanId: 'plan-1',
    client: { kind: 'claude-code', configuredPath: '' },
    scope: { workspaceId: 'w', agentId: 'a', projectPath: root },
    session: { appSessionId: 's1' },
    instance: { id: 'inst-1', generation: 1 },
    privateResourceDirectory: missingDir,
  });
  assert.deepEqual(result, {});
});
