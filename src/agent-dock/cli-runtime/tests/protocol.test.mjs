import test from 'node:test';
import assert from 'node:assert/strict';
import { validateRequest, parseRequest, validateResponse } from '../protocol.mjs';
import { runProcess } from '../common/process.mjs';
import { fileURLToPath } from 'node:url';
const base = operation => ({ protocolVersion: 1, requestId: 'op-1', operation,
  client: { kind: 'codex', configuredPath: 'C:/tools/codex.exe' },
  scope: { workspaceId: 'w', agentId: 'a', projectPath: 'E:/project' } });
const prepare = operation => ({ ...base(operation), session: { appSessionId: 's' }, instance: { id: 'i', generation: 1 }, privateResourceDirectory: 'C:/temp/i' });
test('version, duplicate keys, size, unknown fields and invalid scope rejected', () => {
  assert.equal(validateRequest({ ...base('probe'), protocolVersion: 2 }).ok, false);
  assert.equal(parseRequest('{"requestId":"a","requestId":"b"}').ok, false);
  assert.equal(parseRequest(' '.repeat(1048577)).ok, false);
  assert.equal(validateRequest({ ...base('probe'), extra: true }).ok, false);
  for (const key of ['__proto__', 'constructor']) {
    assert.equal(parseRequest(JSON.stringify({ ...base('probe'), client: { kind: 'pi', configuredPath: '' } }).replace(/}$/, `,"${key}":{}}`)).ok, false);
  }
  assert.equal(validateRequest({ ...base('probe'), scope: { workspaceId: 'w' } }).ok, false);
});
test('new and resume have distinct native identity contracts', () => {
  assert.equal(validateRequest(prepare('prepare-resume')).error.code, 'MissingNativeSessionId');
  assert.equal(validateRequest({ ...prepare('prepare-new'), session: { appSessionId: 's', nativeSessionId: 'old' } }).ok, false);
  assert.equal(validateRequest(prepare('prepare-new')).ok, true);
  assert.equal(validateRequest({ ...prepare('prepare-resume'), session: { appSessionId: 's', nativeSessionId: 'native' } }).ok, true);
});
test('bootstrap scope cannot contain session or instance identities', () => {
  assert.equal(validateRequest({ ...base('installation-plan'), session: { appSessionId: 's' } }).ok, false);
});
test('cleanup requires complete original prepare locator and owner identity', () => {
  const request = { ...prepare('prepare-new'), operation: 'cleanup-plan', launchPlanId: 'plan' };
  assert.equal(validateRequest(request).ok, true);
  for (const key of ['privateResourceDirectory', 'instance', 'session']) {
    const missing = { ...request };
    delete missing[key];
    assert.equal(validateRequest(missing).ok, false);
  }
  assert.equal(validateRequest({ ...request, privateResourceDirectory: '../outside' }).ok, false);
});
test('pagination and echoed request identity are validated', () => {
  const request = base('list-sessions');
  const reply = { protocolVersion: 1, requestId: request.requestId, operation: request.operation, scope: request.scope, ok: true,
    result: { entries: [], complete: true, sourceRevision: 'r', errors: [] } };
  assert.equal(validateResponse(reply, request).ok, true);
  assert.equal(validateResponse({ ...reply, scope: { projectPath: 'E:/project', agentId: 'a', workspaceId: 'w' } }, request).ok, true);
  assert.equal(validateResponse({ ...reply, result: { ...reply.result, nextCursor: 'next' } }, request).ok, false);
  assert.equal(validateResponse({ ...reply, requestId: 'wrong' }, request).ok, false);
});
test('driver accepts stdin and emits exactly one JSON response', async () => {
  const driver = fileURLToPath(new URL('../driver.mjs', import.meta.url));
  const result = await runProcess(process.execPath, [driver], { input: JSON.stringify({ ...base('probe'), client: { kind: 'pi', configuredPath: '' } }) });
  assert.equal(result.code, 0);
  assert.equal(result.stderr, '');
  const reply = JSON.parse(result.stdout);
  assert.equal(reply.error.code, 'UnsupportedClient');
  assert.equal(reply.requestId, 'op-1');
});
test('driver rejects malformed UTF-8 identity bytes from real stdin', async () => {
  const driver = fileURLToPath(new URL('../driver.mjs', import.meta.url));
  const encoded = JSON.stringify({ ...base('probe'), requestId: 'BYTE_MARKER' }).split('BYTE_MARKER');
  const input = Buffer.concat([Buffer.from(encoded[0]), Buffer.from([0xff]), Buffer.from(encoded[1])]);
  const result = await runProcess(process.execPath, [driver], { input });
  assert.equal(JSON.parse(result.stdout).error.code, 'InvalidUtf8');
});

test('host integration is local bounded and prepare-only', () => {
    const host = { hostPid: 1234, eventPipe: String.raw`\\.\pipe\agent-dock-event-fixture` };
    assert.equal(validateRequest({ ...prepare('prepare-new'), hostIntegration: host }).ok, true);
    for (const changed of [{ hostPid: 0 }, { hostPid: 4294967296 }, { hostPid: 1.5 }, { eventPipe: String.raw`\\remote\pipe\agent-dock-event` }, { eventPipe: host.eventPipe + '\n' }, { extra: true }]) {
        assert.equal(validateRequest({ ...prepare('prepare-new'), hostIntegration: { ...host, ...changed } }).ok, false);
    }
    assert.equal(validateRequest({ ...base('probe'), hostIntegration: host }).ok, false);
});
test('installation strategy is required and restricts executable tools', () => {
    const request = base('installation-plan');
    const strategy = { title: 'Install', officialSource: 'https://developers.openai.com/codex/cli/', scope: 'user', prerequisites: ['npm'], steps: [{ tool: 'npm', argv: ['install', '--global', '@openai/codex@0.157.1'], description: 'Official package' }] };
    const response = { ...request, ok: true, result: { launchPlanId: 'strategy-id', strategy } };
    delete response.client;
    assert.equal(validateResponse(response, request).ok, true);
    for (const bad of [undefined, { ...strategy, steps: [] }, { ...strategy, officialSource: 'http://example.com' }, { ...strategy, officialSource: 'https://:' }, { ...strategy, officialSource: 'https://[invalid' }, { ...strategy, steps: [{ ...strategy.steps[0], tool: 'shell' }] }]) {
        assert.equal(validateResponse({ ...response, result: { launchPlanId: 'strategy-id', strategy: bad } }, request).ok, false);
    }
});
