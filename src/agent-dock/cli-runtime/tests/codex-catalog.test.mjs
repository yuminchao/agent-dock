import test from 'node:test';
import assert from 'node:assert/strict';
import * as fs from 'node:fs/promises';
import path from 'node:path';
import os from 'node:os';
import { listSessions } from '../clients/codex.mjs';
import { validateResponse } from '../protocol.mjs';

test('redirected CODEX_HOME loads the catalog while refusing links inside it', async t => {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), 'codex-home-link-'));
  try {
    const home = path.join(root, 'actual-home');
    const alias = path.join(root, '.codex');
    const sessions = path.join(home, 'sessions');
    await fs.mkdir(sessions, { recursive: true });
    const linkType = process.platform === 'win32' ? 'junction' : 'dir';
    await fs.symlink(home, alias, linkType);
    const id = '00000000-0000-0000-0000-000000000001';
    await fs.writeFile(path.join(sessions, 'rollout.jsonl'), JSON.stringify({
      type: 'session_meta', payload: { id, cwd: root, source: 'cli' },
    }) + '\n');
    const updated = new Date('2026-01-02T03:04:05Z');
    await fs.utimes(path.join(sessions, 'rollout.jsonl'), updated, updated);
    await fs.writeFile(path.join(home, 'session_index.jsonl'), JSON.stringify({ id, thread_name: 'Redirected session' }) + '\n');
    const request = { client: { kind: 'codex', configuredPath: 'fixture.exe' }, scope: { projectPath: root } };
    const runtime = { env: { CODEX_HOME: alias }, probe: async () => ({ version: '0.157.1' }), logger: { warn() {} } };
    const result = await listSessions(request, runtime);
    assert.equal(result.complete, true);
    assert.deepEqual(result.entries.map(({nativeId, title}) => [nativeId, title]), [[id, 'Redirected session']]);
    assert.equal(result.entries[0].updatedAt, updated.getTime());
    const other = path.join(root, 'other');
    await fs.mkdir(other);
    await fs.symlink(other, path.join(sessions, 'unexpected-link'), linkType);
    const partial = await listSessions(request, runtime);
    assert.equal(partial.complete, false);
    assert.deepEqual(partial.errors.map(error => error.code), ['LinkedMetadata']);
    assert.deepEqual(partial.entries.map(entry => entry.nativeId), [id]);
  } finally { await fs.rm(root, { recursive: true, force: true }); }
});

test('real metadata pages bind revisions, preserve partial entries, and cancel', async () => {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), 'codex-catalog-'));
  try {
    const sessions = path.join(root, 'sessions'); await fs.mkdir(sessions);
    const request = { client: { kind: 'codex', configuredPath: 'fixture.exe' }, scope: { projectPath: root } };
    const runtime = { env: { CODEX_HOME: root }, probe: async () => ({ version: '0.157.1' }) };
    for (let i = 0; i < 201; i++) {
      const id = `00000000-0000-0000-0000-${String(i).padStart(12, '0')}`;
      await fs.writeFile(path.join(sessions, `${i}.jsonl`), JSON.stringify({ type: 'session_meta', payload: { id, cwd: root, source: 'cli' } }) + '\nSENSITIVE_BODY');
    }
    const first = await listSessions(request, runtime); assert.equal(first.entries.length, 200); assert.ok(first.nextCursor);

 for (const raw of [
   `{"revision":"bad","revision":"${first.sourceRevision}","offset":200}`,
   `{"revision":"${first.sourceRevision}","offset":0,"offset":200}`,
   `{"revision":{"nested":1,"nested":2},"revision":"${first.sourceRevision}","offset":200}`,
   `{"revision":"${first.sourceRevision}","\\u006fffset":0,"offset":200}`,
 ]) { const cursor=Buffer.from(raw).toString('base64url'); await assert.rejects(listSessions({ ...request, cursor }, runtime),{code:'InvalidCursor'}); }
    const encode = value => Buffer.from(JSON.stringify(value)).toString('base64url');
    for (const cursor of [encode(null), encode([]), encode({ revision: first.sourceRevision, offset: 400 }), encode({ revision: first.sourceRevision, offset: 0 }), encode({ revision: first.sourceRevision, offset: 200, extra: true }), encode({ offset: 200 }), 'x'.repeat(4097)]) {
      await assert.rejects(listSessions({ ...request, cursor }, runtime), { code: 'InvalidCursor' });
    }
    await assert.rejects(listSessions({ ...request, cursor: encode({ revision: 'old', offset: 200 }) }, runtime), { code: 'SourceRevisionMismatch' });
    const last = await listSessions({ ...request, cursor: first.nextCursor }, runtime); assert.equal(last.entries.length, 1); assert.equal(last.complete, true);
    await fs.writeFile(path.join(sessions, 'bad.jsonl'), 'bad');
    await assert.rejects(listSessions({ ...request, cursor: first.nextCursor }, runtime), { code: 'SourceRevisionMismatch' });
    const partial = await listSessions(request, runtime);
    const tail = await listSessions({ ...request, cursor: partial.nextCursor }, runtime);
    assert.equal(tail.entries.length, 1); assert.equal(tail.complete, false); assert.ok(tail.errors.length); assert.equal(tail.nextCursor, undefined);
    await assert.rejects(listSessions(request, { ...runtime, signal: AbortSignal.abort() }), { code: 'Cancelled' });
  } finally { await fs.rm(root, { recursive: true, force: true }); }
});

test('project isolation, title index, subagents, UTF8 and linked metadata remain partial', async t => {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), 'codex-isolation-'));
  try {
    const a = path.join(root, 'a', 'same'); const b = path.join(root, 'b', 'same');
    await fs.mkdir(a, { recursive: true }); await fs.mkdir(b, { recursive: true });
    const sessions = path.join(root, 'sessions'); await fs.mkdir(sessions);
    const id = i => `00000000-0000-0000-0000-${String(i).padStart(12, '0')}`;
    const write = (i, cwd, source) => fs.writeFile(path.join(sessions, `${i}.jsonl`), JSON.stringify({ type: 'session_meta', payload: { id: id(i), cwd, source } }) + '\nPRIVATE_BODY');
    await write(1, a, 'cli'); await write(2, b, 'exec'); await write(3, a, { subagent: 'review' }); await write(4, a, 'vscode');
    await fs.writeFile(path.join(root, 'session_index.jsonl'), JSON.stringify({ id: id(1), thread_name: '标题' }) + '\n');
    const request = { protocolVersion: 1, requestId: 'catalog', operation: 'list-sessions', client: { kind: 'codex', configuredPath: 'C:/fixture.exe' }, scope: { workspaceId: 'w', agentId: 'a', projectPath: a } };
    const runtime = { env: { CODEX_HOME: root }, probe: async () => ({ version: '0.157.1' }) };
    const clean = await listSessions(request, runtime);
    assert.equal(clean.complete, true); assert.deepEqual(clean.entries.map(e => e.nativeId), [id(1), id(4)]); assert.equal(clean.entries[0].title, '标题');
    await write(5, path.join(root, 'old-computer', 'same'), 'cli');
    await write(6, b, 'unrecognized-source');
    const migrated = await listSessions(request, runtime);
    assert.equal(migrated.complete, true);
    assert.deepEqual(migrated.entries.map(e => e.nativeId), [id(1), id(4)]);
    await write(6, a, 'unrecognized-source');
    const unsupported = await listSessions(request, runtime);
    assert.equal(unsupported.complete, false);
    assert.ok(unsupported.errors.some(e => e.code === 'UnsupportedSource'));
    await fs.unlink(path.join(sessions, '6.jsonl'));
    if (process.platform === 'win32') {
      await write(1, path.toNamespacedPath(a), 'cli');
      const namespaced = await listSessions({ ...request, scope: { ...request.scope, projectPath: path.toNamespacedPath(a).toUpperCase() } }, runtime);
      assert.equal(namespaced.entries.length, 2); assert.equal(namespaced.complete, true);
    }
    await fs.writeFile(path.join(sessions, 'invalid.jsonl'), Buffer.from([0xff, 10]));
    const partial = await listSessions(request, runtime);
    assert.equal(partial.complete, false); assert.equal(partial.entries.length, 2);
    assert.equal(validateResponse({ protocolVersion: 1, requestId: request.requestId, operation: request.operation, scope: request.scope, ok: true, result: partial }, request).ok, true);
    assert.notEqual(clean.sourceRevision, partial.sourceRevision);
    await fs.writeFile(path.join(root, 'session_index.jsonl'), JSON.stringify({ id: id(1), thread_name: '更新' }) + '\n');
    assert.notEqual((await listSessions(request, runtime)).sourceRevision, partial.sourceRevision);
    await t.test('symlink refusal', async st => {
      try { await fs.symlink(path.join(root, 'b'), path.join(sessions, 'linked'), process.platform === 'win32' ? 'junction' : 'dir'); }
      catch (e) { if (e.code === 'EPERM') { st.skip('Windows symlink privilege unavailable'); return; } throw e; }
      assert.ok((await listSessions(request, runtime)).errors.some(e => e.code === 'LinkedMetadata'));
    });
  } finally { await fs.rm(root, { recursive: true, force: true }); }
});
