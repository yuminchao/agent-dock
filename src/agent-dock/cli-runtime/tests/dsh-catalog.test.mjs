import test from 'node:test';
import assert from 'node:assert/strict';
import {mkdtemp,mkdir,writeFile,rm,symlink,utimes} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {zstdCompressSync} from 'node:zlib';
import {scan} from '../../adapters/dsh/session-catalog.mjs';
import {listSessions} from '../clients/dsh-catalog.mjs';
import {validateResponse} from '../protocol.mjs';
async function fixture(fn){const root=await mkdtemp(join(tmpdir(),'dsh-matrix-'));try{const project=join(root,'project');await mkdir(project);await mkdir(join(root,'sessions'));await fn(root,project);}finally{await rm(root,{recursive:true,force:true});}}
async function session(root,project,id,extra={}){const dir=join(root,'sessions/group',id);await mkdir(dir,{recursive:true});const file=join(dir,'session.v3.jsonl.zstd');await writeFile(file,Buffer.concat([zstdCompressSync(Buffer.from(JSON.stringify({type:'session',version:3,id,cwd:project,createdAt:42,...extra})+'\n')),Buffer.from('bad body')]));return file;}
test('missing root cancellation deadline links corruption fatal UTF8 limits',()=>fixture(async(root,project)=>{
 await assert.rejects(scan(join(root,'missing'),project),{code:'MetadataMissing'});
 await assert.rejects(scan(root,project,{signal:AbortSignal.abort()}),{code:'Cancelled'});
 await assert.rejects(scan(root,project,{deadline:0}),{code:'Timeout'});
 const file=await session(root,project,'session-good');assert.equal((await scan(root,project)).entries[0].nativeId,'session-good');
 await writeFile(file,Buffer.from('bad first frame'));assert.equal((await scan(root,project,{details:true})).errors[0].code,'InvalidZstdHeader');
 await writeFile(file,zstdCompressSync(Buffer.from([255,10])));assert.equal((await scan(root,project,{details:true})).entries.length,0);
 await writeFile(file,zstdCompressSync(Buffer.alloc(1048577,65)));assert.equal((await scan(root,project,{details:true})).entries.length,0);
 await rm(file);await symlink(project,file,'junction');assert.equal((await scan(root,project,{details:true})).errors[0].code,'NativeMetadataLinkRejected');
}));
test('cache identity witness changes revision despite identical fallback title; filters subagent and other project',()=>fixture(async(root,project)=>{
 await session(root,project,'main-session-exact');await session(root,project,'session-child',{delegationDepth:1});await session(root,root,'session-other');
 const cache=join(root,'storages/session_projcache/sessions');await mkdir(cache,{recursive:true});const file=join(cache,'main-session-exact.json');
 const c={record:{identity:{createdAt:41,cwd:project,formatVersion:3},rows:{title:{val:'bad'}}}};await writeFile(file,JSON.stringify(c));const a=await scan(root,project,{details:true});
 c.record.identity.createdAt=40;await writeFile(file,JSON.stringify(c));const b=await scan(root,project,{details:true});assert.deepEqual(a.entries,b.entries);assert.notEqual(a.sourceRevision,b.sourceRevision);assert.equal(a.entries.length,1);
}));
test('DSH directory pages expose native creation time and transcript modification time',()=>fixture(async(root,project)=>{
 const createdAt=Date.UTC(2026,10,29,1);
 const updatedAt=Date.UTC(2026,10,29,2);
 const file=await session(root,project,'timed-session',{createdAt});
 await utimes(file,new Date(updatedAt),new Date(updatedAt));
 await session(root,project,'old-session',{createdAt:0});

 const page=await listSessions({scope:{projectPath:project}},{root,verifiedVersion:'0.0.1'});
 assert.deepEqual(page.entries.find(entry=>entry.nativeId==='timed-session'),{
  nativeId:'timed-session',title:'timed-session',createdAt,updatedAt,projectPath:project,isSubagent:false,
 });
 assert.equal(page.entries.find(entry=>entry.nativeId==='old-session').createdAt,undefined);
 assert.deepEqual((await scan(root,project)).entries.find(entry=>entry.nativeId==='timed-session'),{
  nativeId:'timed-session',title:'timed-session',
 });
}));
test('201 entries strict cursor revision and protocol envelope',()=>fixture(async(root,project)=>{
 for(let i=0;i<201;i++)await session(root,project,`session-${String(i).padStart(3,'0')}`);
 const request={protocolVersion:1,requestId:'dsh-test',operation:'list-sessions',client:{kind:'dsh',configuredPath:''},scope:{workspaceId:'w',agentId:'a',projectPath:project}};const runtime={root,verifiedVersion:'0.0.1'};
 const first=await listSessions(request,runtime);assert.equal(first.entries.length,200);assert.equal(first.complete,false);const last=await listSessions({...request,cursor:first.nextCursor},runtime);assert.equal(last.entries.length,1);assert.equal(last.complete,true);
 assert.equal(validateResponse({protocolVersion:1,requestId:request.requestId,operation:request.operation,scope:request.scope,ok:true,result:first},request).ok,true);
 for(const raw of ['!',Buffer.from('{"offset":200,"offset":200,"revision":"x"}').toString('base64url'),Buffer.from('{').toString('base64url')])await assert.rejects(listSessions({...request,cursor:raw},runtime),{code:'InvalidCursor'});
 await session(root,project,'session-new');await assert.rejects(listSessions({...request,cursor:first.nextCursor},runtime),{code:'SourceRevisionMismatch'});
}));
test('inner scan cancellation and bounded errors',()=>fixture(async(root,project)=>{
 const file=await session(root,project,'session-cancel');let checks=0;await assert.rejects(scan(root,project,{signal:{get aborted(){return ++checks>7;}}}),{code:'Cancelled'});
 for(let i=0;i<102;i++){const file=await session(root,project,`session-bad-${i}`);await writeFile(file,Buffer.from('bad header'));}
 const result=await scan(root,project,{details:true});assert.equal(result.errors.length,101);assert.equal(result.errors.at(-1).code,'MetadataErrorsTruncated');
}));
