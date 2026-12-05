import { scan } from '../../adapters/dsh/session-catalog.mjs';
import { rejectDuplicateKeys } from '../common/strict-json.mjs';
const fail=code=>Object.assign(new Error(code),{code});
/** 将统一只读扫描转为严格分页目录。
 * Args: request 为目录请求，runtime 提供已验证根。
 * Returns: 目录页与稳定修订。
 * Raises: 元数据、取消与游标错误。
 */
export async function listSessions(request,runtime={}) {
 if(runtime.verifiedVersion!=='0.0.1'||!runtime.root)throw fail('UnsupportedVersion');
 const result=await scan(runtime.root,request.scope.projectPath,{details:true,signal:request.signal??runtime.signal});
 const all=result.entries.sort((a,b)=>a.nativeId.localeCompare(b.nativeId)).map(e=>({...e,projectPath:request.scope.projectPath,isSubagent:false}));
 const sourceRevision=result.sourceRevision; let offset=0;
 if(request.cursor!==undefined){let c;try{const raw=request.cursor;if(typeof raw!=='string'||raw.length>4096||!/^[A-Za-z0-9_-]+$/.test(raw)||Buffer.from(raw,'base64url').toString('base64url')!==raw)throw 0;const t=new TextDecoder('utf-8',{fatal:true}).decode(Buffer.from(raw,'base64url'));c=JSON.parse(t);rejectDuplicateKeys(t);if(!c||Object.keys(c).sort().join(',')!=='offset,revision'||typeof c.revision!=='string'||!Number.isSafeInteger(c.offset)||c.offset<200||c.offset%200)throw 0;}catch{throw fail('InvalidCursor');}if(c.revision!==sourceRevision)throw fail('SourceRevisionMismatch');if(c.offset>=all.length)throw fail('InvalidCursor');offset=c.offset;}
 if(request.sourceRevision&&request.sourceRevision!==sourceRevision)throw fail('SourceRevisionMismatch');
 const nextCursor=offset+200<all.length?Buffer.from(JSON.stringify({revision:sourceRevision,offset:offset+200})).toString('base64url'):undefined;
 return {entries:all.slice(offset,offset+200),sourceRevision,errors:result.errors,complete:!nextCursor&&!result.errors.length,...(nextCursor?{nextCursor}:{})};
}
