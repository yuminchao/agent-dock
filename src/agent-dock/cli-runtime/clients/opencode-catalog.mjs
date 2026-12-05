import { rejectDuplicateKeys } from '../common/strict-json.mjs';
import * as fs from 'node:fs/promises';
import path from 'node:path';
import os from 'node:os';
import { createHash } from 'node:crypto';
const fail = code => Object.assign(new Error(code), { code });
const normalize = value => process.platform === 'win32' ? value.replaceAll('\\', '/').toLowerCase() : value;
async function unlinked(file) {
  let current = path.resolve(file); let leaf;
  while (true) {
    const info = await fs.lstat(current);
    if (info.isSymbolicLink()) throw fail('LinkedMetadata');
    leaf ??= info;
    const parent = path.dirname(current); if (parent === current) return leaf;
    current = parent;
  }
}
/** 只读查询已验证版本的会话元数据。
 * Args: request 为目录请求；runtime 提供版本、环境及取消信号。
 * Returns: 带稳定修订号的目录页。
 * Raises: 取消、超时、元数据结构或读取错误。
 */
export async function listSessions(request, runtime = {}) {
  if (!['1.17.11', '1.19.5'].includes(runtime.verifiedVersion)) throw fail('UnsupportedVersion');
  const deadline = performance.now() + 5000;
  const check = () => { if ((runtime.signal ?? request.signal)?.aborted) throw fail('Cancelled'); if (performance.now() > deadline) throw fail('Timeout'); };
  check();
  const env = runtime.env ?? process.env;
  const root = path.join(env.XDG_DATA_HOME ?? path.join(os.homedir(), '.local/share'), 'opencode');
  if (env.OPENCODE_DB === ':memory:') throw fail('UnsupportedMetadataSource');
  const file = path.resolve(root, env.OPENCODE_DB ?? 'opencode.db');
  let handle; let db;
  try {
    const before = await unlinked(file); handle = await fs.open(file, 'r');
    const opened = await handle.stat();
    if (!opened.isFile() || before.dev !== opened.dev || before.ino !== opened.ino) throw fail('LinkedMetadata');
    for (const suffix of ['-wal', '-shm']) { try { await unlinked(file + suffix); } catch (e) { if (e.code !== 'ENOENT') throw e; } }
    // WAL 缺失共享索引时，拒绝可能创建用户文件的读取。
    try { await fs.access(file + '-wal'); try { await fs.access(file + '-shm'); } catch { throw fail('ReadOnlyMetadataUnavailable'); } } catch (e) { if (e.code !== 'ENOENT') throw e; }
    const project = normalize(await fs.realpath(request.scope.projectPath));
    const { DatabaseSync } = await import('node:sqlite');
    check(); db = new DatabaseSync(file, { readOnly: true });
    db.exec('PRAGMA query_only=ON; PRAGMA busy_timeout=50');
    const columns = db.prepare('PRAGMA table_info(session)').all().map(row => row.name);
    if (!['id', 'title', 'directory', 'parent_id', 'time_archived'].every(name => columns.includes(name))) throw fail('UnsupportedMetadataSchema');
    const entries = []; const errors = []; let errorCount = 0; const evidence = [];
    const statement = db.prepare('SELECT id,title,directory,parent_id,time_archived FROM session LIMIT 20001');
    let count = 0;
    for (const row of statement.iterate()) {
      check(); if (++count > 20000) throw fail('MetadataLimit'); evidence.push(row);
      try {
        if (row.parent_id !== null || row.time_archived !== null) continue;
        if (!/^ses_[a-zA-Z0-9]+$/.test(row.id) || typeof row.directory !== 'string' || !path.isAbsolute(row.directory) || typeof row.title !== 'string') throw fail('InvalidMetadata');
        if (normalize(await fs.realpath(row.directory)) !== project) continue;
        entries.push({ nativeId: row.id, title: row.title || row.id, projectPath: request.scope.projectPath, isSubagent: false });
      } catch (e) { errorCount++; if (errors.length < 100) errors.push({ code: e.code === 'InvalidMetadata' ? e.code : 'ReadFailed', stage: 'list-sessions', message: 'Unable to verify session metadata', retryable: false }); }
    }
    if (errorCount > 100) errors.push({ code: 'MetadataErrorsTruncated', stage: 'list-sessions', message: `${errorCount - 100} additional errors`, retryable: false });
    const after = await unlinked(file);
    if (after.dev !== opened.dev || after.ino !== opened.ino) throw fail('LinkedMetadata');
    entries.sort((a, b) => a.nativeId.localeCompare(b.nativeId));
    evidence.sort((a, b) => String(a.id).localeCompare(String(b.id)));
    const sourceRevision = createHash('sha256').update(JSON.stringify([project, evidence])).digest('hex');
    let offset = 0;
    if (request.cursor !== undefined) {
      const raw = request.cursor; let cursor;
      try { if (typeof raw !== 'string' || raw.length > 4096 || !/^[A-Za-z0-9_-]+$/.test(raw) || Buffer.from(raw, 'base64url').toString('base64url') !== raw) throw 0; const text = new TextDecoder('utf-8', { fatal: true }).decode(Buffer.from(raw, 'base64url')); cursor = JSON.parse(text); rejectDuplicateKeys(text); } catch { throw fail('InvalidCursor'); }
      if (!cursor || Object.keys(cursor).sort().join(',') !== 'offset,revision' || typeof cursor.revision !== 'string' || !Number.isSafeInteger(cursor.offset) || cursor.offset < 200 || cursor.offset % 200) throw fail('InvalidCursor');
      if (cursor.revision !== sourceRevision) throw fail('SourceRevisionMismatch');
      if (cursor.offset >= entries.length) throw fail('InvalidCursor'); offset = cursor.offset;
    }
    if (request.sourceRevision && request.sourceRevision !== sourceRevision) throw fail('SourceRevisionMismatch');
    check(); const nextCursor = offset + 200 < entries.length ? Buffer.from(JSON.stringify({ revision: sourceRevision, offset: offset + 200 })).toString('base64url') : undefined;
    return { entries: entries.slice(offset, offset + 200), sourceRevision, complete: !nextCursor && !errors.length, errors, ...(nextCursor ? { nextCursor } : {}) };
  } catch (e) { throw fail(['Cancelled', 'Timeout', 'LinkedMetadata', 'UnsupportedMetadataSchema', 'MetadataLimit', 'InvalidCursor', 'SourceRevisionMismatch', 'ReadOnlyMetadataUnavailable'].includes(e.code) ? e.code : e.code === 'ENOENT' ? 'MetadataMissing' : 'ReadFailed'); }
  finally { db?.close(); await handle?.close(); }
}
