import test from 'node:test';
import assert from 'node:assert/strict';
import * as fs from 'node:fs/promises';
import path from 'node:path';
import os from 'node:os';
import { prepare, installationPlan, cleanupPlan } from '../clients/codex.mjs';
import { validateRequest } from '../protocol.mjs';
import * as codex from '../clients/codex.mjs';
import { readOwnedPlan } from '../common/resources.mjs';

test('rename forwards the exact native session and Unicode title through the CLI protocol', async () => {
  const nativeId = '12345678-1234-1234-1234-123456789abc';
  const request = { protocolVersion: 1, requestId: 'rename', operation: 'rename-session',
    client: { kind: 'codex', configuredPath: '' }, scope: { workspaceId: 'w', agentId: 'a', projectPath: process.cwd() },
    nativeId, title: '  会话标题  ' };
  assert.equal(validateRequest(request).ok, true);
  const adapter = createClientHandler(codex, {
    probe: async () => ({ resolvedExecutable: process.execPath }),
    runProcess: async (executable, args, options) => {
      assert.equal(executable, process.execPath);
      assert.deepEqual(args, ['app-server', '--listen', 'stdio://']);
      assert.equal(options.cwd, process.cwd());
      const messages = options.input.trim().split('\n').map(line => JSON.parse(line));
      assert.deepEqual(messages.at(-1), { id: 2, method: 'thread/name/set', params: { threadId: nativeId, name: '会话标题' } });
      return { code: 0, stdout: '{"id":1,"result":{}}\n{"id":2,"result":{}}\n' };
    },
  });
  assert.deepEqual((await dispatch(request, { codex: adapter })).result, {});
  assert.equal((await dispatch({ ...request, title: '  ' }, { codex: adapter })).error.code, 'InvalidSessionTitle');
});

test('prepare produces real owned new/resume plans and preserves literal hook templates', async t => {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), 'codex-launch-'));
  t.after(() => fs.rm(root, { recursive: true, force: true }));
  await fs.mkdir(path.join(root, 'adapters/codex'), { recursive: true });
  await fs.writeFile(path.join(root, 'agent-dock-mcp.exe'), '');
  await fs.writeFile(path.join(root, 'adapters/codex/hook-mcp.mjs'), '');
  const runtime = { applicationRoot: root, probe: async () => ({ resolvedExecutable: process.execPath, version: '0.157.1', capabilities: { newSession: true, resumeExact: true } }) };
  for (const resume of [false, true]) {
    const request = { requestId: 'op', operation: resume ? 'prepare-resume' : 'prepare-new', client: { kind: 'codex', configuredPath: '' }, scope: { workspaceId: 'w', agentId: 'a', projectPath: root }, session: { appSessionId: 's' }, instance: { id: 'i', generation: 1 }, privateResourceDirectory: path.join(root, resume ? 'resume' : 'new'), hostIntegration: { hostPid: 123, eventPipe: '\\\\.\\pipe\\agent-dock-test' } };
    if (resume) request.session.nativeSessionId = '12345678-1234-1234-1234-123456789abc';
    await assert.rejects(prepare({ ...request, hostIntegration: undefined }, runtime), { code: 'MissingHostIntegration' });
    const result = await prepare(request, runtime);
    const owned = { ...request, launchPlanId: result.launchPlanId };
    const plan = await readOwnedPlan(owned);
    assert.equal(plan.configuredPath, '');
    assert.equal(plan.cwd, await fs.realpath(root));
    assert.ok(plan.argv.some(arg => arg.includes('${hook_event_name}')));
    assert.deepEqual(plan.allowedEnvironmentChanges, { AGENT_DOCK_EVENT_PIPE: request.hostIntegration.eventPipe });
    if (resume) assert.deepEqual(plan.argv.slice(-2), ['resume', request.session.nativeSessionId]);
    const manifest = JSON.parse(await fs.readFile(path.join(request.privateResourceDirectory, 'owned-resources.json')));
    assert.equal(manifest.owner.instance.generation, 1);
    await cleanupPlan({ ...owned, operation: 'cleanup-plan' });
  }
});
test('installation strategy is stable and read only', () => {
  assert.deepEqual(installationPlan(), installationPlan());
  assert.equal(installationPlan().strategy.steps[0].tool, 'npm');
});
import { createClientHandler, dispatch } from '../driver.mjs';
import * as client from '../clients/codex.mjs';
import { nativeProjectPath } from '../clients/codex-launch.mjs';
import { validateResponse } from '../protocol.mjs';

test('namespace, TOML, memory and actual response schema contracts', async t => {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), 'codex 中文 space-'));
  t.after(() => fs.rm(root, { recursive: true, force: true }));
  await fs.mkdir(path.join(root, 'adapters/codex'), { recursive: true });
  await fs.writeFile(path.join(root, 'agent-dock-mcp.exe'), '');
  await fs.writeFile(path.join(root, 'adapters/codex/hook-mcp.mjs'), '');
  const runtime = { applicationRoot: root, probe: async () => ({ resolvedExecutable: process.execPath, version: '0.157.1', capabilities: { newSession: true, resumeExact: true } }) };
  const handler = createClientHandler(client, runtime);
  const slash = String.fromCharCode(92);
  assert.equal(nativeProjectPath(slash + slash + '?' + slash + 'UNC' + slash + 'server' + slash + 'share'), slash + slash + 'server' + slash + 'share');
  for (const [memory, bot] of [[false, false], [true, false], [true, true]]) {
    const request = { protocolVersion: 1, requestId: 'op', operation: 'prepare-new', client: { kind: 'codex', configuredPath: '' }, scope: { workspaceId: 'w', agentId: 'a', projectPath: slash + slash + '?' + slash + root }, session: { appSessionId: 's' }, instance: { id: 'i', generation: 1 }, privateResourceDirectory: path.join(root, memory ? 'memory' : 'plain'), hostIntegration: { hostPid: 123, eventPipe: '\\\\.\\pipe\\agent-dock-event' } };
    if (memory) request.hostIntegration.memoryPipe = '\\\\.\\pipe\\agent-dock-memory';
    if (bot) {
      request.hostIntegration.memoryPipe += '-bot';
      request.privateResourceDirectory += '-bot';
    }
    const reply = await dispatch(request, { codex: handler });
    assert.equal(reply.ok, true, JSON.stringify(reply));
    assert.equal(validateResponse(reply, request).ok, true);
    const plan = await readOwnedPlan({ ...request, launchPlanId: reply.result.launchPlanId });
    assert.equal(plan.cwd, await fs.realpath(root));
    const values = Object.fromEntries(plan.argv.filter(arg => arg.startsWith('mcp_servers.')).map(arg => { const i = arg.indexOf('='); return [arg.slice(0, i), JSON.parse(arg.slice(i + 1))]; }));
    assert.equal(values['mcp_servers.agent_dock_hook.command'], process.execPath);
    assert.deepEqual(values['mcp_servers.agent_dock_hook.args'], [path.join(root, 'adapters/codex/hook-mcp.mjs')]);
    assert.equal(Boolean(values['mcp_servers.agent_dock_memory.command']), memory);
    assert.deepEqual(values['mcp_servers.agent_dock_bot_history.args'], bot ?
      ['--pipe', request.hostIntegration.memoryPipe + '-history', '--host-pid', '123', '--bot-history'] : undefined);
    if (memory) {
      const args = values['mcp_servers.agent_dock_memory.args'];
      assert.deepEqual(args.slice(0, 5), ['--pipe', request.hostIntegration.memoryPipe, '--host-pid', '123', '--audit-context']);
      assert.deepEqual(JSON.parse(args[5]), { workspace_id: 'w', session_id: 's', generation: 1 });
    }
    const cleanup = { ...request, operation: 'cleanup-plan', launchPlanId: reply.result.launchPlanId };
    assert.equal(validateResponse(await handler(cleanup), cleanup).ok, true);
  }
  const request = { protocolVersion: 1, requestId: 'install', operation: 'installation-plan', client: { kind: 'codex', configuredPath: '' }, scope: { workspaceId: 'w', agentId: 'a', projectPath: root } };
  const before = await fs.readdir(root);
  assert.equal(validateResponse(await handler(request), request).ok, true);
  assert.deepEqual(await fs.readdir(root), before);
});

test('driver preserves catalog stable errors and redacts unknown errors', async () => {
  const request = { protocolVersion: 1, requestId: 'list', operation: 'list-sessions', client: { kind: 'codex', configuredPath: '' }, scope: { workspaceId: 'w', agentId: 'a', projectPath: process.cwd() } };
  for (const code of ['SourceRevisionMismatch', 'InvalidCursor', 'Cancelled', 'OutputLimitExceeded', 'secret']) {
    const handler = createClientHandler({ listSessions: async () => { throw Object.assign(new Error('secret'), { code }); } });
    const reply = await dispatch(request, { codex: handler });
    assert.equal(reply.error.code, code === 'secret' ? 'AdapterFailed' : code);
    assert.equal(validateResponse(reply, request).ok, true);
  }
});

test('invalid context, UUID, capabilities and missing resources create no private files', async t => {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), 'codex-reject-'));
  t.after(() => fs.rm(root, { recursive: true, force: true }));
  const request = { requestId: 'op', operation: 'prepare-new', client: { kind: 'codex', configuredPath: '' }, scope: { workspaceId: 'w', agentId: 'a', projectPath: root }, session: { appSessionId: 's' }, instance: { id: 'i', generation: 1 }, privateResourceDirectory: path.join(root, 'private'), hostIntegration: { hostPid: 123, eventPipe: '\\\\.\\pipe\\agent-dock-test' } };
  const verified = { resolvedExecutable: process.execPath, version: '0.157.1', capabilities: { newSession: true, resumeExact: true } };
  const runtime = { applicationRoot: root, probe: async () => verified };
  for (const [change, code] of [[{ hostIntegration: undefined }, 'MissingHostIntegration'], [{ operation: 'prepare-resume', session: { appSessionId: 's', nativeSessionId: 'bad' } }, 'InvalidNativeSessionId'], [{ session: { appSessionId: 's', nativeSessionId: 'forbidden' } }, 'InvalidNativeSessionId'], [{ scope: { ...request.scope, projectPath: path.join(root, 'absent') } }, 'InvalidProjectPath'], [{}, 'RuntimeResourceMissing']]) {
    await assert.rejects(prepare({ ...request, ...change }, runtime), { code });
    await assert.rejects(fs.stat(request.privateResourceDirectory), { code: 'ENOENT' });
  }
  await assert.rejects(prepare(request, { ...runtime, probe: async () => ({ ...verified, capabilities: { newSession: false } }) }), { code: 'UnsupportedCapability' });
});

import { applicationRootFromModule } from '../clients/codex-launch.mjs';
import { pathToFileURL } from 'node:url';
import { runProcess } from '../common/process.mjs';
test('default distribution root and actual staged driver prepare require no root injection', async t => {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), 'codex-default-root-'));
  t.after(() => fs.rm(root, { recursive: true, force: true }));
  assert.equal(applicationRootFromModule(pathToFileURL(path.join(root, 'cli-runtime/clients/codex-launch.mjs')).href), root + path.sep);
  await fs.cp(new URL('../', import.meta.url), path.join(root, 'cli-runtime'), { recursive: true });
  await fs.mkdir(path.join(root, 'adapters/codex'), { recursive: true });
  await fs.writeFile(path.join(root, 'agent-dock-mcp.exe'), '');
  await fs.writeFile(path.join(root, 'adapters/codex/hook-mcp.mjs'), '');
  const request = { protocolVersion: 1, requestId: 'default-root', operation: 'prepare-new', client: { kind: 'codex', configuredPath: '' }, scope: { workspaceId: 'w', agentId: 'a', projectPath: root }, session: { appSessionId: 's' }, instance: { id: 'i', generation: 1 }, privateResourceDirectory: path.join(root, 'private'), hostIntegration: { hostPid: process.pid, eventPipe: '\\\\.\\pipe\\agent-dock-default-test' } };
  const child = await runProcess(process.execPath, [path.join(root, 'cli-runtime/driver.mjs')], { input: JSON.stringify(request) });
  const reply = JSON.parse(child.stdout);
  assert.equal(reply.ok, true, child.stdout);
  assert.equal(validateResponse(reply, request).ok, true);
  const plan = await readOwnedPlan({ ...request, launchPlanId: reply.result.launchPlanId });
  assert.ok(plan.argv.some(arg => arg.includes(path.join(root, 'adapters/codex/hook-mcp.mjs').replaceAll('\\', '\\\\'))));
  await cleanupPlan({ ...request, operation: 'cleanup-plan', launchPlanId: reply.result.launchPlanId });
});

test('probe caches verified capabilities by executable fingerprint and invalidates on binary change or explicit probe', async t => {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), 'codex-probe-cache-'));
  t.after(() => fs.rm(root, { recursive: true, force: true }));
  const fakeExe = path.join(root, 'codex.exe');
  const cachePath = path.join(root, 'probe-cache.json');
  await fs.writeFile(fakeExe, 'v1');
  let calls = 0;
  let inFlight = 0;
  let maxConcurrency = 0;
  const runFake = async (_exe, args) => {
    calls += 1;
    inFlight += 1;
    maxConcurrency = Math.max(maxConcurrency, inFlight);
    await new Promise(resolve => setTimeout(resolve, 25));
    inFlight -= 1;
    if (args[0] === '--version') return { code: 0, stdout: 'codex-cli 0.172.0\n' };
    if (args[0] === '--help') return { code: 0, stdout: 'Commands:\n  exec\n  resume\n' };
    if (args[0] === 'resume') return { code: 0, stdout: 'Usage: codex resume [SESSION_ID]\n' };
    throw new Error('unexpected args');
  };
  const makeRequest = operation => ({
    requestId: `req-${operation}-${calls}`,
    operation,
    client: { kind: 'codex', configuredPath: fakeExe },
    cwd: root,
  });
  const runtime = { runProcess: runFake, probeCachePath: cachePath, env: {} };

  const first = await codex.probe(makeRequest('prepare-resume'), runtime);
  assert.equal(first.version, '0.172.0');
  assert.equal(first.capabilities.resumeExact, true);
  assert.equal(calls, 3);
  assert.ok(maxConcurrency >= 2, `expected parallel version/help probe, got maxConcurrency=${maxConcurrency}`);

  const second = await codex.probe(makeRequest('list-sessions'), runtime);
  assert.equal(second.version, '0.172.0');
  assert.equal(second.capabilities.resumeExact, true);
  assert.equal(calls, 3, 'cache hit should skip spawning codex subprocesses');

  const explicit = await codex.probe(makeRequest('probe'), runtime);
  assert.equal(explicit.version, '0.172.0');
  assert.equal(calls, 6, 'explicit probe operation must bypass cache');

  await fs.writeFile(fakeExe, 'v2-updated-binary');
  const afterUpdate = await codex.probe(makeRequest('prepare-resume'), runtime);
  assert.equal(afterUpdate.version, '0.172.0');
  assert.equal(calls, 9, 'binary size/mtime change must invalidate cache');

  await fs.writeFile(cachePath, '{corrupted-json');
  const afterCorrupt = await codex.probe(makeRequest('prepare-resume'), runtime);
  assert.equal(afterCorrupt.version, '0.172.0');
  assert.equal(calls, 12, 'corrupted cache should degrade gracefully to live probe');
});
