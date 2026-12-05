import test from 'node:test';
import assert from 'node:assert/strict';
import { mkdtemp, mkdir, writeFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { zstdCompressSync } from 'node:zlib';
import { scan } from './session-catalog.mjs';

test('dsh header scopes project and cache title requires matching physical identity', async () => {
  const root = await mkdtemp(join(tmpdir(), 'dock-dsh-catalog-'));
  try {
    const project = join(root, 'project'), other = join(root, 'other');
    await mkdir(project); await mkdir(other);
    const id = 'main-session-00000000-0000-4000-8000-000000000001';
    const dir = join(root, 'sessions/group', id); await mkdir(dir, { recursive: true });
    const header = { type: 'session', version: 3, id, cwd: project, createdAt: 42, delegationDepth: 0 };
    const file = join(dir, 'session.v3.jsonl.zstd');
    await writeFile(file, Buffer.concat([zstdCompressSync(Buffer.from(JSON.stringify(header) + '\n')), Buffer.from('body deliberately not a valid frame')]));
    const cache = join(root, 'storages/session_projcache/sessions'); await mkdir(cache, { recursive: true });
    const record = { identity: { createdAt: 42, cwd: project, formatVersion: 3 }, rows: { title: { val: 'native title' } } };
    await writeFile(join(cache, id + '.json'), JSON.stringify({ version: 1, record }));
    assert.deepEqual((await scan(root, project)).entries, [{ nativeId: id, title: 'native title' }]);
    assert.deepEqual((await scan(root, other)).entries, []);
    record.identity.createdAt = 41; await writeFile(join(cache, id + '.json'), JSON.stringify({ version: 1, record }));
    assert.equal((await scan(root, project)).entries[0].title, id);
    await writeFile(file, Buffer.from('torn header'));
    const invalid = await scan(root, project); assert.equal(invalid.entries.length, 0); assert.notEqual(invalid.error, '');
  } finally { await rm(root, { recursive: true, force: true }); }
});
