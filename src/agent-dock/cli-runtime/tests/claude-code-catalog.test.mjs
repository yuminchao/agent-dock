import test from 'node:test';
import assert from 'node:assert/strict';
import * as fs from 'node:fs/promises';
import path from 'node:path';
import os from 'node:os';
import { listSessions } from '../clients/claude-code.mjs';
import { validateResponse } from '../protocol.mjs';
const id = i => `00000000-0000-0000-0000-${String(i).padStart(12, '0')}`;
async function setup(t) {
 const root = await fs.mkdtemp(path.join(os.tmpdir(), 'claude-catalog-')); t.after(()=>fs.rm(root,{recursive:true,force:true}));
 const folder=path.join(root,'projects','project'); await fs.mkdir(folder,{recursive:true});
 const request={protocolVersion:1,requestId:'catalog',operation:'list-sessions',client:{kind:'claude-code',configuredPath:'C:/fixture.exe'},scope:{workspaceId:'w',agentId:'a',projectPath:root}};
 const runtime={env:{CLAUDE_CONFIG_DIR:root},probe:async()=>({version:'2.1.283'})};
 const write=(i,extra={},suffix='')=>fs.writeFile(path.join(folder,`${id(i)}.jsonl`),JSON.stringify({type:'user',sessionId:id(i),cwd:root,isSidechain:false,...extra})+'\n'+suffix);
 const list=async(req=request)=>{ const result=await listSessions(req,runtime); assert.equal(validateResponse({protocolVersion:1,requestId:req.requestId,operation:req.operation,scope:req.scope,ok:true,result},req).ok,true); return result; };
 return {root,folder,request,runtime,write,list};
}
test('project main records, titles, partial corruption and junction refusal',async t=>{
 const f=await setup(t); await f.write(1,{},JSON.stringify({type:'custom-title',sessionId:id(1),customTitle:'标题'})+'\n');
 await f.write(2,{isSidechain:true}); await f.write(3,{agentId:'child'});
 const other=path.join(f.root,'other');await fs.mkdir(other);await f.write(4,{cwd:other});
 await fs.mkdir(path.join(f.folder,'subagents'));await fs.writeFile(path.join(f.folder,'subagents',`${id(5)}.jsonl`),'{}');
 let result=await f.list();assert.equal(result.complete,true);assert.deepEqual(result.entries.map(e=>e.nativeId),[id(1)]);assert.equal(result.entries[0].title,'标题');
 await f.write(6,{},'bad\n');result=await f.list();assert.equal(result.entries.length,2);assert.equal(result.complete,false);
 await fs.writeFile(path.join(f.folder,`${id(7)}.jsonl`),Buffer.from([255,10]));result=await f.list();assert.equal(result.complete,false);
 await fs.symlink(other,path.join(f.folder,'linked'),process.platform==='win32'?'junction':'dir');assert.ok((await f.list()).errors.some(e=>e.code==='LinkedMetadata'));
 await assert.rejects(listSessions(f.request,{...f.runtime,signal:AbortSignal.abort()}),{code:'Cancelled'});
});
test('201 records paginate, reject malformed bounds and invalidate changed titles',async t=>{
 const f=await setup(t);for(let i=0;i<201;i++)await f.write(i);
 const first=await f.list();assert.equal(first.entries.length,200);assert.ok(first.nextCursor);assert.equal((await f.list({...f.request,cursor:first.nextCursor})).entries.length,1);

 for (const raw of [
   `{"revision":"bad","revision":"${first.sourceRevision}","offset":200}`,
   `{"revision":"${first.sourceRevision}","offset":0,"offset":200}`,
   `{"revision":{"nested":1,"nested":2},"revision":"${first.sourceRevision}","offset":200}`,
   `{"revision":"${first.sourceRevision}","\\u006fffset":0,"offset":200}`,
 ]) { const cursor=Buffer.from(raw).toString('base64url'); await assert.rejects(f.list({...f.request,cursor}),{code:'InvalidCursor'}); }
 for(const offset of [0,1,400])await assert.rejects(f.list({...f.request,cursor:Buffer.from(JSON.stringify({revision:first.sourceRevision,offset})).toString('base64url')}),{code:'InvalidCursor'});
 await f.write(1,{},JSON.stringify({type:'custom-title',sessionId:id(1),customTitle:'更新'}));await assert.rejects(f.list({...f.request,cursor:first.nextCursor}),{code:'SourceRevisionMismatch'});
});
test('namespace paths, default IDs, mismatch and bounded lines',async t=>{
 const f=await setup(t);await f.write(1);
 if(process.platform==='win32'){
  await f.write(1,{cwd:path.toNamespacedPath(f.root).toUpperCase()});
  assert.equal((await f.list({...f.request,scope:{...f.request.scope,projectPath:path.toNamespacedPath(f.root).toUpperCase()}})).entries[0].title,id(1));
 }
 await f.write(2,{sessionId:id(3)});assert.equal((await f.list()).entries.length,1);
 await fs.writeFile(path.join(f.folder,`${id(4)}.jsonl`),'x'.repeat(8*1024*1024+1));
 const result=await f.list();assert.equal(result.complete,false);assert.ok(result.errors.some(e=>e.code==='MetadataLimit'));
});
test('conflicting supported identity makes whole file unusable',async t=>{
 const f=await setup(t);const other=path.join(f.root,'other');await fs.mkdir(other);
 const row=(sessionId,cwd)=>JSON.stringify({type:'assistant',sessionId,cwd,isSidechain:false});
 await f.write(1,{},row(id(9),f.root));await f.write(2,{},row(id(2),other));await f.write(3,{},JSON.stringify({type:'summary',summary:'safe'}));
 const result=await f.list();assert.deepEqual(result.entries.map(e=>e.nativeId),[id(3)]);assert.equal(result.complete,false);assert.ok(result.errors.some(e=>e.code==='InvalidMetadata'));
});
test('thousands of malformed lines produce bounded schema compatible errors',async t=>{
 const f=await setup(t);await f.write(1,{},'bad\n'.repeat(5000));const result=await f.list();assert.equal(result.entries.length,1);assert.equal(result.complete,false);assert.ok(result.errors.length<=101);assert.ok(Buffer.byteLength(JSON.stringify(result))<30000);assert.match(result.errors.at(-1).message,/5000/);assert.equal(result.sourceRevision,(await f.list()).sourceRevision);
});
