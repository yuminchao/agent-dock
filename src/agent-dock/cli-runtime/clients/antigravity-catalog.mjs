import { rejectDuplicateKeys } from '../common/strict-json.mjs';
import * as fs from 'node:fs/promises';
import path from 'node:path';
import os from 'node:os';
import { createHash } from 'node:crypto';
import { fileURLToPath } from 'node:url';

const fail = code => Object.assign(new Error(code), { code });
const uuid = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/i;
const nativePath = value => value.replace(/^\\\\\?\\UNC\\/i, '\\\\').replace(/^\\\\\?\\/, '');
const normalize = value => nativePath(value).replaceAll('\\', '/').replace(/\/$/, '').toLowerCase();

/** 定位 Antigravity CLI 数据目录，支持环境变量覆盖。
 * Args: env 为环境变量对象。
 * Returns: antigravity-cli 根目录绝对路径。
 */
export const antigravityHome = env => env.ANTIGRAVITY_CLI_HOME || path.join(env.USERPROFILE ?? os.homedir(), '.gemini', 'antigravity-cli');

/** 检查目标元数据文件自身不是符号链接，允许其所在数据目录本身通过软链接或 Junction 迁移。
 * Args: file 为已解析真实数据目录下的目标绝对路径。
 * Returns: 目标文件自身 stat。
 * Raises: LinkedMetadata 或文件系统错误。
 */
async function unlinked(file) {
  const info = await fs.lstat(path.resolve(file));
  if (info.isSymbolicLink()) throw fail('LinkedMetadata');
  return info;
}

/** 解析 Antigravity 时间戳（兼容空格分隔与超过 3 位的小数秒）。
 * Args: raw 为数据库中的时间字符串或毫秒数。
 * Returns: 正整数 UTC 毫秒或 undefined。
 */
function parseTimestampMs(raw) {
  if (typeof raw === 'number' && Number.isSafeInteger(raw) && raw > 0) return raw;
  if (typeof raw !== 'string') return undefined;
  const trimmed = raw.trim();
  if (!trimmed) return undefined;
  const normalized = trimmed
    .replace(/^(\d{4}-\d{2}-\d{2})\s+(\d{2}:\d{2}:\d{2})/, '$1T$2')
    .replace(/(\.\d{3})\d+/, '$1');
  const parsed = Date.parse(normalized);
  return Number.isSafeInteger(parsed) && parsed > 0 ? parsed : undefined;
}

/** 将 file:// URI 转换为本地路径；非 file URI 返回 null。
 * Args: uri 为 workspace_uris 中的单条记录。
 * Returns: 本地路径或 null。
 */
function uriToLocalPath(uri) {
  if (typeof uri !== 'string' || !uri.trim()) return null;
  if (/^file:\/\//i.test(uri)) {
    try { return fileURLToPath(uri); } catch { return null; }
  }
  return path.isAbsolute(uri) ? uri : null;
}

/** 规范化单行回退预览标题。
 * Args: preview 为消息预览文本。
 * Returns: 压缩空白并截断至 120 字符的标题。
 */
function normalizePreview(preview) {
  if (typeof preview !== 'string') return '';
  const collapsed = preview.replace(/[\r\n\t]+/g, ' ').replace(/\s+/g, ' ').trim();
  return collapsed.length > 120 ? collapsed.slice(0, 120) : collapsed;
}

/** 从本机 conversation_summaries.db 只读生成 Antigravity 会话目录页。
 * Args: request 为标准目录请求；runtime 提供环境与取消信号。
 * Returns: 最多 200 条记录及完整性、错误和稳定修订号。
 * Raises: Cancelled、Timeout、LinkedMetadata、ReadOnlyMetadataUnavailable、UnsupportedMetadataSchema、MetadataLimit、InvalidCursor、SourceRevisionMismatch。
 */
export async function listSessions(request, runtime = {}) {
  const deadline = performance.now() + 15000;
  let stage = 'realpath';
  const check = () => {
    if ((runtime.signal ?? request.signal)?.aborted) throw fail('Cancelled');
    if (performance.now() > deadline) {
      const err = fail('Timeout');
      err.stage = stage;
      throw err;
    }
  };
  check();
  const env = runtime.env ?? process.env;
  const home = antigravityHome(env);
  const project = normalize(await fs.realpath(nativePath(request.scope.projectPath)));
  let realHome;
  try {
    realHome = await fs.realpath(home);
  } catch (error) {
    if (error.code === 'ENOENT' || error.code === 'ENOTDIR') {
      const sourceRevision = createHash('sha256').update(JSON.stringify([project, []])).digest('hex');
      if (request.cursor !== undefined) throw fail('InvalidCursor');
      if (request.sourceRevision && request.sourceRevision !== sourceRevision) throw fail('SourceRevisionMismatch');
      return { entries: [], complete: true, sourceRevision, errors: [] };
    }
    throw fail('ReadFailed');
  }
  const file = path.join(realHome, 'conversation_summaries.db');

  try {
    await fs.lstat(file);
  } catch (error) {
    if (error.code === 'ENOENT' || error.code === 'ENOTDIR') {
      const sourceRevision = createHash('sha256').update(JSON.stringify([project, []])).digest('hex');
      if (request.cursor !== undefined) throw fail('InvalidCursor');
      if (request.sourceRevision && request.sourceRevision !== sourceRevision) throw fail('SourceRevisionMismatch');
      return { entries: [], complete: true, sourceRevision, errors: [] };
    }
    throw fail('ReadFailed');
  }

  let handle;
  let db;
  try {
    const before = await unlinked(file);
    handle = await fs.open(file, 'r');
    const opened = await handle.stat();
    if (!opened.isFile() || before.dev !== opened.dev || before.ino !== opened.ino) throw fail('LinkedMetadata');
    for (const suffix of ['-wal', '-shm']) {
      try { await unlinked(file + suffix); } catch (e) { if (e.code !== 'ENOENT') throw e; }
    }
    try {
      await fs.access(file + '-wal');
      try { await fs.access(file + '-shm'); } catch { throw fail('ReadOnlyMetadataUnavailable'); }
    } catch (e) {
      if (e.code !== 'ENOENT') throw e;
    }

    const { DatabaseSync } = await import('node:sqlite');
    check();
    db = new DatabaseSync(file, { readOnly: true });
    db.exec('PRAGMA query_only=ON; PRAGMA busy_timeout=500');
    const columns = db.prepare('PRAGMA table_info(conversation_summaries)').all().map(row => row.name);
    const required = ['conversation_id', 'title', 'preview', 'workspace_uris', 'last_modified_time', 'parent_conversation_id', 'nesting_depth'];
    if (!required.every(name => columns.includes(name))) throw fail('UnsupportedMetadataSchema');

    const entries = [];
    const errors = [];
    let errorCount = 0;
    const evidence = [];
    const statement = db.prepare(
      'SELECT conversation_id, title, preview, workspace_uris, last_modified_time, parent_conversation_id, nesting_depth FROM conversation_summaries LIMIT 20001'
    );
    let count = 0;
    for (const row of statement.iterate()) {
      check();
      if (++count > 20000) throw fail('MetadataLimit');
      evidence.push([row.conversation_id, row.title, row.preview, row.workspace_uris, row.last_modified_time, row.parent_conversation_id, row.nesting_depth]);
      try {
        if ((typeof row.parent_conversation_id === 'string' && row.parent_conversation_id.trim() !== '') ||
            (typeof row.nesting_depth === 'number' && row.nesting_depth > 0)) {
          continue;
        }
        if (typeof row.conversation_id !== 'string' || !uuid.test(row.conversation_id) || typeof row.workspace_uris !== 'string') {
          throw fail('InvalidMetadata');
        }
        let uris;
        try { uris = JSON.parse(row.workspace_uris); } catch { throw fail('InvalidMetadata'); }
        if (!Array.isArray(uris)) throw fail('InvalidMetadata');

        let matched = false;
        for (const uri of uris) {
          const local = uriToLocalPath(uri);
          if (!local) continue;
          let resolved;
          try {
            resolved = normalize(await fs.realpath(nativePath(local)));
          } catch (e) {
            if (e.code === 'ENOENT' || e.code === 'ENOTDIR') {
              resolved = normalize(local);
            } else {
              throw e;
            }
          }
          if (resolved === project) { matched = true; break; }
        }
        if (!matched) continue;

        const rawTitle = typeof row.title === 'string' ? row.title.trim() : '';
        const fallbackPreview = normalizePreview(row.preview);
        const title = rawTitle || fallbackPreview || row.conversation_id;
        const updatedAt = parseTimestampMs(row.last_modified_time);
        entries.push({
          nativeId: row.conversation_id,
          title,
          projectPath: request.scope.projectPath,
          isSubagent: false,
          ...(updatedAt ? { updatedAt } : {}),
        });
      } catch (e) {
        errorCount++;
        if (errors.length < 100) {
          errors.push({ code: e.code === 'InvalidMetadata' ? e.code : 'ReadFailed', stage: 'list-sessions', message: 'Unable to verify session metadata', retryable: false });
        }
      }
    }
    if (errorCount > 100) {
      errors.push({ code: 'MetadataErrorsTruncated', stage: 'list-sessions', message: `${errorCount - 100} additional errors`, retryable: false });
    }
    const after = await unlinked(file);
    if (after.dev !== opened.dev || after.ino !== opened.ino) throw fail('LinkedMetadata');

    entries.sort((a, b) => a.nativeId.localeCompare(b.nativeId));
    evidence.sort((a, b) => String(a[0]).localeCompare(String(b[0])));
    const sourceRevision = createHash('sha256').update(JSON.stringify([project, evidence])).digest('hex');

    let offset = 0;
    if (request.cursor !== undefined) {
      const raw = request.cursor;
      let cursor;
      try {
        if (typeof raw !== 'string' || raw.length > 4096 || !/^[A-Za-z0-9_-]+$/.test(raw) || Buffer.from(raw, 'base64url').toString('base64url') !== raw) throw 0;
        const text = new TextDecoder('utf-8', { fatal: true }).decode(Buffer.from(raw, 'base64url'));
        cursor = JSON.parse(text);
        rejectDuplicateKeys(text);
      } catch { throw fail('InvalidCursor'); }
      if (!cursor || Object.keys(cursor).sort().join(',') !== 'offset,revision' ||
          typeof cursor.revision !== 'string' || !Number.isSafeInteger(cursor.offset) ||
          cursor.offset < 200 || cursor.offset % 200) throw fail('InvalidCursor');
      if (cursor.revision !== sourceRevision) throw fail('SourceRevisionMismatch');
      if (cursor.offset >= entries.length) throw fail('InvalidCursor');
      offset = cursor.offset;
    }
    if (request.sourceRevision && request.sourceRevision !== sourceRevision) throw fail('SourceRevisionMismatch');
    check();
    const nextCursor = offset + 200 < entries.length
      ? Buffer.from(JSON.stringify({ revision: sourceRevision, offset: offset + 200 })).toString('base64url')
      : undefined;
    return {
      entries: entries.slice(offset, offset + 200),
      sourceRevision,
      complete: !nextCursor && !errors.length,
      errors,
      ...(nextCursor ? { nextCursor } : {}),
    };
  } catch (e) {
    throw fail(['Cancelled', 'Timeout', 'LinkedMetadata', 'UnsupportedMetadataSchema', 'MetadataLimit', 'InvalidCursor', 'SourceRevisionMismatch', 'ReadOnlyMetadataUnavailable'].includes(e.code)
      ? e.code
      : e.code === 'ENOENT' ? 'MetadataMissing' : 'ReadFailed');
  } finally {
    db?.close();
    await handle?.close();
  }
}
