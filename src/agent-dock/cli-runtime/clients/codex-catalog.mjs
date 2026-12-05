import { rejectDuplicateKeys } from '../common/strict-json.mjs';
import * as fs from 'node:fs/promises';
import path from 'node:path';
import os from 'node:os';
import { createHash } from 'node:crypto';
import { logger } from '../common/logging.mjs';

const fail = code => Object.assign(new Error(code), { code });
const normalize = value => value.replace(/^\\\\\?\\UNC\\/i, '\\\\').replace(/^\\\\\?\\/, '').replaceAll('\\', '/').replace(/\/$/, '').toLowerCase();
const uuid = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/i;
const nativePath = value => value.replace(/^\\\\\?\\UNC\\/i, '\\\\').replace(/^\\\\\?\\/, '');
export const codexHome = env => env.CODEX_HOME ?? path.join(os.homedir(), '.codex');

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

/** 有界读取元数据，头部模式遇到第一行立即停止。
 * Args: file 文件；first 是否仅取首行；check 取消检查。
 * Returns: UTF-8 元数据文本及最后写入时间。
 * Raises: MetadataLimit、Cancelled 或文件系统错误。
 */
async function bounded(file, first, check) {
  const before = await unlinked(file);
  const handle = await fs.open(file, 'r');
  const chunks = []; let total = 0;
  const limit = first ? 65536 : 4 * 1024 * 1024;
  try {
    const opened = await handle.stat();
    if (!opened.isFile() || opened.dev !== before.dev || opened.ino !== before.ino) throw fail('LinkedMetadata');
    while (true) {
      check(); const buffer = Buffer.alloc(first ? 1024 : 16384);
      const { bytesRead } = await handle.read(buffer, 0, buffer.length, null);
      if (!bytesRead) break;
      const bytes = buffer.subarray(0, bytesRead);
      const end = first ? bytes.indexOf(10) : -1;
      chunks.push(end < 0 ? bytes : bytes.subarray(0, end));
      total += end < 0 ? bytesRead : end;
      if (total > limit) throw fail('MetadataLimit');
      if (end >= 0) break;
    }
    const after = await unlinked(file);
    if (after.dev !== opened.dev || after.ino !== opened.ino) throw fail('LinkedMetadata');
    return { text: new TextDecoder('utf-8', { fatal: true }).decode(Buffer.concat(chunks)), updatedAt: Math.trunc(after.mtimeMs) };
  } finally { await handle.close(); }
}

/** 从本机只读元数据生成目录页。
 * Args: request 包含项目作用域、目录修订和游标；runtime 提供环境及取消信号。
 * Returns: 最多 200 条记录及完整性、错误和版本摘要。
 * Raises: Cancelled、SourceRevisionMismatch 或 InvalidCursor。
 */
export async function listSessions(request, runtime = {}) {
  const check = () => { if (runtime.signal?.aborted) throw fail('Cancelled'); };
  check();
  const configuredHome = codexHome(runtime.env ?? process.env);
  // Codex 主目录可以重定向。解析入口后，会话目录及其内容仍走现有链接检查。
  const home = await fs.realpath(configuredHome).catch(error => {
    if (error.code === 'ENOENT') return configuredHome;
    throw error;
  });
  const errors = []; const records = new Map(); const evidence = [];
  const project = normalize(await fs.realpath(nativePath(request.scope.projectPath)));
  const sessionsRoot = path.join(home, 'sessions');
  const linkedLocations = new Map();
  const error = (file, code) => {
    errors.push({ code, stage: 'list-sessions', message: 'Unable to verify session metadata', retryable: false });
    evidence.push(`${file}:${code}`);
    if (code === 'LinkedMetadata') {
      const location = file === 'session_index.jsonl' ? 'title-index' : file === sessionsRoot ? 'sessions-root' : 'sessions-entry';
      linkedLocations.set(location, (linkedLocations.get(location) ?? 0) + 1);
    }
  };
  const titles = new Map();
  try {
    const index = path.join(home, 'session_index.jsonl');
    if ((await fs.lstat(index)).isSymbolicLink()) throw fail('LinkedMetadata');
    const { text } = await bounded(index, false, check); evidence.push(text);
    const lines = text.split('\n'); if (lines.length > 20000) throw fail('MetadataLimit');
    for (const line of lines.filter(Boolean)) { const row = JSON.parse(line); if (!uuid.test(row.id) || typeof row.thread_name !== 'string') throw fail('InvalidIndex'); titles.set(row.id, row.thread_name); }
  } catch (e) { if (e.code === 'Cancelled') throw e; if (e.code !== 'ENOENT') error('session_index.jsonl', e.code ?? 'InvalidIndex'); }
  async function walk(dir) {
    check();
    try {
      await unlinked(dir);
      const children = await fs.readdir(dir, { withFileTypes: true });
      children.sort((a, b) => a.name.localeCompare(b.name));
      for (const child of children) {
        check(); const file = path.join(dir, child.name);
        if (child.isSymbolicLink()) { error(file, 'LinkedMetadata'); continue; }
        if (child.isDirectory()) { await walk(file); continue; }
        if (!child.isFile() || !child.name.endsWith('.jsonl')) continue;
        try {
          const { text, updatedAt } = await bounded(file, true, check); evidence.push(file, text);
          const row = JSON.parse(text); const meta = row.payload;
          if (row.type !== 'session_meta' || !meta || !uuid.test(meta.id) || typeof meta.cwd !== 'string') throw fail('InvalidMetadata');
          if (typeof meta.source === 'object' && meta.source !== null && 'subagent' in meta.source) continue;
          const recordedPath = nativePath(meta.cwd);
          let cwd;
          try {
            cwd = normalize(await fs.realpath(recordedPath));
          } catch (e) {
            if (e.code === 'ENOENT' && path.isAbsolute(recordedPath) && normalize(recordedPath) !== project) continue;
            throw e;
          }
          if (cwd !== project) continue;
          if (!['cli', 'exec', 'vscode'].includes(meta.source)) throw fail('UnsupportedSource');
          if (!records.has(meta.id)) {
            const createdAt = typeof meta.timestamp === 'string' ? Date.parse(meta.timestamp) : NaN;
            evidence.push(updatedAt);
            records.set(meta.id, { nativeId: meta.id, title: titles.get(meta.id) || meta.id, projectPath: request.scope.projectPath, isSubagent: false,
              ...(Number.isSafeInteger(createdAt) && createdAt > 0 ? { createdAt } : {}),
              ...(Number.isSafeInteger(updatedAt) && updatedAt > 0 ? { updatedAt } : {}) });
          }
        } catch (e) { if (e.code === 'Cancelled') throw e; error(file, e.code ?? 'InvalidMetadata'); }
      }
    } catch (e) { if (e.code === 'Cancelled') throw e; error(dir, e.code ?? 'ReadFailed'); }
  }
  await walk(sessionsRoot); check();
  const log = runtime.logger ?? logger;
  for (const [metadataLocation, issueCount] of linkedLocations)
    log.warn('catalog_linked_metadata', { operation: 'list-sessions', clientKind: 'codex', requestId: request.requestId, metadataLocation, issueCount, code: 'LinkedMetadata' });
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
