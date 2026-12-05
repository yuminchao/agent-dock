import { open, readdir, lstat, realpath, readFile } from 'node:fs/promises';
import { join, resolve, dirname, basename } from 'node:path';
import * as zlib from 'node:zlib';
import { createHash } from 'node:crypto';
import { fileURLToPath } from 'node:url';

// 解析独立压缩帧的边界；不解压会话正文。
function frameEnd(b) {
  if (b.length < 5) return;
  if (b.readUInt32LE() !== 0xFD2FB528) throw Error('InvalidZstdHeader');
  const d = b[4], single = !!(d & 32), size = d >>> 6, dictionary = d & 3;
  if (d & 24) throw Error('InvalidZstdDescriptor');
  let p = 5 + (single ? 0 : 1) + (dictionary === 3 ? 4 : dictionary) + (size === 0 ? (single ? 1 : 0) : 1 << size);
  if (p > b.length) return;
  for (;;) {
    if (p + 3 > b.length) return;
    const block = b.readUIntLE(p, 3); p += 3;
    const type = (block >>> 1) & 3;
    if (type === 3) throw Error('InvalidZstdBlock');
    p += type === 1 ? 1 : block >>> 3;
    if (p > b.length) return;
    if (block & 1) { p += d & 4 ? 4 : 0; return p <= b.length ? p : undefined; }
  }
}
const failure = code => Object.assign(new Error(code), { code });
const witness = s => [s.dev, s.ino, s.size, s.mtimeMs, s.ctimeMs];
/** 检查祖先和文件身份，拒绝符号链接与 junction。
 * Args: path 为待读取路径。
 * Returns: 叶节点状态。
 * Raises: NativeMetadataLinkRejected 或文件系统错误。
 */
async function safe(path) {
  let leaf;
  for (let p = resolve(path);;) {
    const info = await lstat(p); leaf ??= info;
    if (info.isSymbolicLink()) throw failure('NativeMetadataLinkRejected');
    const parent = dirname(p); if (p === parent) return leaf; p = parent;
  }
}
/** 通过普通文件句柄读取有界元数据，完成前复核物理身份。
 * Args: path 为文件，check 为期限检查，compressed 表示只解压首帧。
 * Returns: JSON、物理见证、内容摘要和已复核的修改时间。
 * Raises: 读取、压缩、身份、UTF8、取消或期限错误。
 */
async function metadata(path, check, compressed, cache = false) {
  check(); const before = await safe(path);
  if (!before.isFile()) throw failure('NativeMetadataLinkRejected');
  if (cache && before.size > 8388608) throw failure('CacheLimit');
  const file = await open(path, 'r');
  try {
    const opened = await file.stat();
    if (!opened.isFile() || opened.dev !== before.dev || opened.ino !== before.ino) throw failure('NativeMetadataLinkRejected');
    let bytes = Buffer.alloc(0), plain;
    for (let n = 0; n < (cache ? 1025 : 128); ++n) {
      check(); const chunk = Buffer.alloc(8192); const { bytesRead } = await file.read(chunk);
      if (!bytesRead) { if (cache) { plain = bytes; break; } throw failure('IncompleteNativeHeader'); }
      bytes = Buffer.concat([bytes, chunk.subarray(0, bytesRead)]);
      if (cache) { if (bytes.length > 8388608) throw failure('CacheLimit'); continue; }
      const end = compressed ? frameEnd(bytes) : bytes.indexOf(10) + 1;
      if (!end) continue;
      try { plain = compressed ? zlib.zstdDecompressSync(bytes.subarray(0, end), { maxOutputLength: 1048576 }) : bytes.subarray(0, end); }
      catch (e) { throw failure(e.code === 'ERR_BUFFER_TOO_LARGE' ? 'NativeHeaderLimit' : 'InvalidZstdHeader'); }
      break;
    }
    if (!plain) throw failure('NativeHeaderLimit');
    check(); const after = await safe(path), final = await file.stat();
    if (JSON.stringify(witness(opened)) !== JSON.stringify(witness(final)) || JSON.stringify(witness(after)) !== JSON.stringify(witness(final))) throw failure('NativeMetadataChanged');
    const text = new TextDecoder('utf-8', { fatal: true }).decode(plain);
    return { value: JSON.parse(cache ? text : text.split('\n')[0]), witness: witness(final), digest: createHash('sha256').update(plain).digest('hex'), updatedAt: Math.trunc(final.mtimeMs) };
  } finally { await file.close(); }
}
/** 扫描当前项目元数据，旧调用保留 entries/error 形状。
 * Args: root 为原生根，project 为项目，options 为取消、期限和详细模式。
 * Returns: 身份验证后的目录及可选修订、错误。
 * Raises: 缺目录、取消、期限、链接根或扫描超限。
 */
export async function scan(root, project, options = {}) {
  const deadline = options.deadline ?? performance.now() + 5000;
  const check = () => { if (options.signal?.aborted) throw failure('Cancelled'); if (performance.now() > deadline) throw failure('Timeout'); };
  check(); if (typeof zlib.zstdDecompressSync !== 'function') throw failure('ZstdUnavailable');
  project = (await realpath(project)).toLowerCase();
  const entries = new Map(), errors = [], evidence = []; let errorCount = 0, count = 0;
  const recordError = (e, file) => { const code = e.code ?? e.message ?? 'ReadFailed'; if (['Cancelled','Timeout','NativeScanLimit'].includes(code)) throw failure(code); errorCount++; evidence.push(['error', file, code]); if (errors.length < 100) errors.push({code,stage:'list-sessions',message:'Unable to verify session metadata',retryable:false}); };
  const touch = () => { check(); if (++count > 20000) throw failure('NativeScanLimit'); };
  async function children(dir) { touch(); await safe(dir); return (await readdir(dir,{withFileTypes:true})).sort((a,b)=>a.name.localeCompare(b.name)); }
  const sessions = join(root,'sessions'); let groups;
  try { groups = await children(sessions); } catch(e) { if(e.code === 'ENOENT') throw failure('MetadataMissing'); throw e; }
  for (const group of groups) {
    touch(); if(group.isSymbolicLink()) { recordError(failure('NativeMetadataLinkRejected'), group.name); continue; } if(!group.isDirectory()) continue;
    const base = join(sessions,group.name);
    let items; try { items = await children(base); } catch(e) { recordError(e,base); continue; }
    for(const item of items) {
      touch(); if(item.isSymbolicLink()) { recordError(failure('NativeMetadataLinkRejected'),item.name); continue; } if(!item.isDirectory()) continue;
      const dir=join(base,item.name); let files;
      try { files=await children(dir); } catch(e) { recordError(e,dir); continue; }
      for(const file of files) {
        touch(); if(!/^session(?:\.v\d+)?\.jsonl(?:\.zstd)?$/.test(file.name)) continue;
        const source=join(dir,file.name);
        try {
          const data=await metadata(source,check,file.name.endsWith('.zstd')); const h=data.value;
          evidence.push(['header',source,data.witness,data.digest]);
          if(h.type!=='session'||h.origin==='subagent'||h.delegationDepth>0||h.parentSession||typeof h.id!=='string'||h.id!==item.name||!/^[\w.-]{1,512}$/.test(h.id)||typeof h.cwd!=='string'||!Number.isSafeInteger(h.createdAt)) continue;
          if((await realpath(h.cwd)).toLowerCase()!==project) continue;
          let title=h.id; const cachePath=join(root,'storages/session_projcache/sessions',h.id+'.json');
          try { const c=await metadata(cachePath,check,false,true); evidence.push(['cache',cachePath,c.witness,c.digest]); const cache=c.value.record;
            if(cache.identity.createdAt===h.createdAt&&cache.identity.cwd===h.cwd&&cache.identity.formatVersion===h.version&&typeof cache.rows.title?.val==='string') title=cache.rows.title.val;
          } catch(e) { if(e.code==='ENOENT') evidence.push(['cacheMissing',cachePath]); else recordError(e,cachePath); }
          const entry = { nativeId: h.id, title };
          if (options.details) {
            if (h.createdAt > 0) entry.createdAt = h.createdAt;
            if (Number.isSafeInteger(data.updatedAt) && data.updatedAt > 0) entry.updatedAt = data.updatedAt;
          }
          entries.set(h.id, entry);
        } catch(e) { recordError(e,source); }
      }
    }
  }
  check(); if(errorCount>100) errors.push({code:'MetadataErrorsTruncated',stage:'list-sessions',message:`Metadata errors: ${errorCount}`,retryable:false});
  return {entries:[...entries.values()],error:errorCount?'部分 dsh 原生元数据暂不可读':'',...(options.details?{errors,sourceRevision:createHash('sha256').update(JSON.stringify([project,evidence])).digest('hex')}:{})};
}
if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  try { const result = await scan(process.argv[2], process.argv[3]); const text = JSON.stringify(result); if (Buffer.byteLength(text) > 60000) throw Error('NativeCatalogOutputLimit'); process.stdout.write(text); }
  catch (e) { process.stdout.write(JSON.stringify({ entries: [], error: e.message })); process.exitCode = 1; }
}
