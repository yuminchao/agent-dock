import { rejectDuplicateKeys } from '../common/strict-json.mjs';
import * as fs from 'node:fs/promises';
import path from 'node:path';
import os from 'node:os';
import { createHash } from 'node:crypto';

const fail = code => Object.assign(new Error(code), { code });
const normalize = value => value.replace(/^\\\\\?\\UNC\\/i, '\\\\').replace(/^\\\\\?\\/, '').replaceAll('\\', '/').replace(/\/$/, '').toLowerCase();
const uuid = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/i;
const nativePath = value => value.replace(/^\\\\\?\\UNC\\/i, '\\\\').replace(/^\\\\\?\\/, '');

/** 检查所有祖先，防止链接目录将读取引入外部位置。
 * Args: file 为待读取绝对路径。
 * Returns: 文件自身的状态。
 * Raises: LinkedMetadata 或文件系统错误。
 */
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

/** 逐行读取主会话元数据，不保留消息正文。
 * Args: request 项目与游标；runtime 已验证版本与环境。
 * Returns: 有界目录页及安全错误。
 * Raises: Cancelled、Timeout、UnsupportedVersion 或游标错误。
 */
export async function listSessions(request, runtime = {}) {
  if (typeof runtime.verifiedVersion !== 'string' || !/^\d+\.\d+\.\d+/.test(runtime.verifiedVersion)) throw fail('UnsupportedVersion');
  const deadline = performance.now() + 5000;
  const check = () => { if ((request.signal ?? runtime.signal)?.aborted) throw fail('Cancelled'); if (performance.now() > deadline) throw fail('Timeout'); };
  check();
  const env = runtime.env ?? process.env;
  const home = env.CLAUDE_CONFIG_DIR ?? path.join(os.homedir(), '.claude');
  const project = normalize(await fs.realpath(nativePath(request.scope.projectPath)));
  const errors = [], evidence = [], records = new Map();
  let errorCount = 0;
  const error = code => {
    errorCount++;
    if (errors.length < 100) errors.push({ code, stage: 'list-sessions', message: 'Unable to verify session metadata', retryable: false });
  };
  async function read(file) {
    const before = await unlinked(file); if (before.size > 128 * 1024 * 1024) throw fail('MetadataLimit');
    const handle = await fs.open(file, 'r');
    let pending = Buffer.alloc(0), total = 0, meta, title, summary, sidechain = false, identityConflict = false;
    const id = path.basename(file, '.jsonl');
    const line = async bytes => {
      if (!bytes.length) return;
      try {
        const row = JSON.parse(new TextDecoder('utf-8', { fatal: true }).decode(bytes));
        if (row.isSidechain === true || row.agentId || row.type === 'subagent') sidechain = true;
        if (row.sessionId !== undefined && row.sessionId !== id) { identityConflict = true; throw fail('InvalidMetadata'); }
        if (['user', 'assistant', 'system'].includes(row.type) && row.sessionId === id && typeof row.cwd === 'string' && typeof row.isSidechain === 'boolean') {
          const cwd = normalize(await fs.realpath(nativePath(row.cwd)));
          if (meta && meta !== cwd) { identityConflict = true; throw fail('InvalidMetadata'); } meta = cwd;
        }
        if (row.type === 'custom-title' && row.sessionId === id && typeof row.customTitle === 'string') title = row.customTitle;
        if (row.type === 'summary' && typeof row.summary === 'string') summary = row.summary;
      } catch (e) { error(e.code ?? 'InvalidMetadata'); }
    };
    try {
      const opened = await handle.stat();
      if (!opened.isFile() || opened.dev !== before.dev || opened.ino !== before.ino) throw fail('LinkedMetadata');
      while (true) {
        check(); const buffer = Buffer.alloc(65536); const { bytesRead } = await handle.read(buffer, 0, buffer.length, null); if (!bytesRead) break;
        total += bytesRead; if (total > 128 * 1024 * 1024) throw fail('MetadataLimit');
        pending = Buffer.concat([pending, buffer.subarray(0, bytesRead)]);
        let end; while ((end = pending.indexOf(10)) >= 0) { if (end > 8 * 1024 * 1024) throw fail('MetadataLimit'); await line(pending.subarray(0, end)); pending = pending.subarray(end + 1); }
        if (pending.length > 8 * 1024 * 1024) throw fail('MetadataLimit');
      }
      await line(pending); const after = await unlinked(file);
      if (after.dev !== opened.dev || after.ino !== opened.ino) throw fail('LinkedMetadata');
      evidence.push([file, after.size, after.mtimeMs, meta, title, summary, sidechain, identityConflict]);
      if (meta === project && !identityConflict && !sidechain && !records.has(id)) records.set(id, { nativeId: id, title: title || summary || id, projectPath: request.scope.projectPath, isSubagent: false });
    } finally { await handle.close(); }
  }
  const projects = path.join(home, 'projects');
  try {
    await unlinked(projects);
    const dirs = (await fs.readdir(projects, { withFileTypes: true })).sort((a,b) => a.name.localeCompare(b.name));
    for (const dir of dirs) {
      check(); const folder = path.join(projects, dir.name);
      try {
        await unlinked(folder); if (!dir.isDirectory()) continue;
        for (const child of (await fs.readdir(folder, { withFileTypes: true })).sort((a,b) => a.name.localeCompare(b.name))) {
          check(); if (child.isSymbolicLink()) { error('LinkedMetadata'); continue; }
          if (!child.isFile() || !child.name.endsWith('.jsonl')) continue;
          if (!uuid.test(path.basename(child.name, '.jsonl'))) { error('InvalidMetadata'); continue; }
          try { await read(path.join(folder, child.name)); } catch (e) { if (['Cancelled', 'Timeout'].includes(e.code)) throw e; error(e.code ?? 'ReadFailed'); }
        }
      } catch (e) { if (['Cancelled', 'Timeout'].includes(e.code)) throw e; error(e.code ?? 'ReadFailed'); }
    }
  } catch (e) { if (['Cancelled', 'Timeout'].includes(e.code)) throw e; if (e.code !== 'ENOENT') error(e.code ?? 'ReadFailed'); }
  if (errorCount > 100) errors.push({ code: 'MetadataErrorsTruncated', stage: 'list-sessions', message: `Metadata errors: ${errorCount} total; first 100 shown`, retryable: false });
  evidence.push([errors.map(e => e.code), errorCount]); check();
  const sourceRevision = createHash('sha256').update(JSON.stringify([project, evidence])).digest('hex');
  const all = [...records.values()].sort((a, b) => a.nativeId.localeCompare(b.nativeId));
  let offset = 0;
  if (request.cursor !== undefined) {
    if (typeof request.cursor !== 'string' || request.cursor.length > 4096 || !/^[A-Za-z0-9_-]+$/.test(request.cursor)) throw fail('InvalidCursor');
    const decoded = Buffer.from(request.cursor, 'base64url');
    if (decoded.toString('base64url') !== request.cursor) throw fail('InvalidCursor');
    let cursor; try { const text = new TextDecoder('utf-8', { fatal: true }).decode(decoded); cursor = JSON.parse(text); rejectDuplicateKeys(text); } catch { throw fail('InvalidCursor'); }
    if (!cursor || Array.isArray(cursor) || typeof cursor !== 'object' || Object.keys(cursor).length !== 2 || !Object.hasOwn(cursor, 'revision') || !Object.hasOwn(cursor, 'offset') || typeof cursor.revision !== 'string' || !cursor.revision || !Number.isSafeInteger(cursor.offset) || cursor.offset < 200 || cursor.offset % 200) throw fail('InvalidCursor');
    if (cursor.revision !== sourceRevision) throw fail('SourceRevisionMismatch');
    if (cursor.offset >= all.length) throw fail('InvalidCursor');
    offset = cursor.offset;
  }
  if (request.sourceRevision && request.sourceRevision !== sourceRevision) throw fail('SourceRevisionMismatch');
  const nextCursor = offset + 200 < all.length ? Buffer.from(JSON.stringify({ revision: sourceRevision, offset: offset + 200 })).toString('base64url') : undefined;
  return { entries: all.slice(offset, offset + 200), complete: !nextCursor && !errors.length, sourceRevision, errors, ...(nextCursor ? { nextCursor } : {}) };
}
