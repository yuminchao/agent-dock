import test from 'node:test';
import assert from 'node:assert/strict';
import { listSessions } from '../clients/opencode-catalog.mjs';
test('reject unsupported version', async () => { await assert.rejects(listSessions({}, {}), { code: 'UnsupportedVersion' }); });
test('cancel before metadata access', async () => { await assert.rejects(listSessions({}, { verifiedVersion: '1.19.5', signal: AbortSignal.abort() }), { code: 'Cancelled' }); });
import { mkdtemp, mkdir, rm, readFile, stat } from 'node:fs/promises';
import path from 'node:path';
import os from 'node:os';
import { DatabaseSync } from 'node:sqlite';
test('real sqlite metadata filters and remains unchanged', async t => {
 const root=await mkdtemp(path.join(os.tmpdir(),'opencode-catalog-')); t.after(()=>rm(root,{recursive:true,force:true}));
 await mkdir(path.join(root,'opencode')); const file=path.join(root,'opencode','opencode.db');
 const db=new DatabaseSync(file);
 db.exec('CREATE TABLE session(id TEXT,title TEXT,directory TEXT,parent_id TEXT,time_archived INTEGER,isvalid INTEGER DEFAULT 1,ctime INTEGER DEFAULT 0,mtime INTEGER DEFAULT 0)');
 const insert=db.prepare('INSERT INTO session(id,title,directory,parent_id,time_archived) VALUES (?,?,?,?,?)');
 insert.run('ses_main','',root,null,null); insert.run('ses_child','child',root,'ses_main',null); insert.run('ses_archived','archived',root,null,1); db.close();
 const before=await readFile(file); const info=await stat(file);
 const result=await listSessions({scope:{projectPath:root}},{verifiedVersion:'1.19.5',env:{XDG_DATA_HOME:root}});
 assert.equal(result.entries.length,1); assert.equal(result.entries[0].title,'ses_main'); assert.equal(result.complete,true);
 assert.deepEqual(await readFile(file),before); assert.equal((await stat(file)).mtimeMs,info.mtimeMs);
});
async function databaseFixture(t, count=1, wal=false) {
 const root=await mkdtemp(path.join(os.tmpdir(),'oc-matrix-')); await mkdir(path.join(root,'opencode'));
 const file=path.join(root,'opencode','opencode.db'); const db=new DatabaseSync(file); if(wal) db.exec('PRAGMA journal_mode=WAL');
 db.exec('CREATE TABLE session(id TEXT,title TEXT,directory TEXT,parent_id TEXT,time_archived INTEGER,isvalid INTEGER DEFAULT 1,ctime INTEGER DEFAULT 0,mtime INTEGER DEFAULT 0)');
 const stmt=db.prepare('INSERT INTO session(id,title,directory) VALUES (?,?,?)'); for(let n=0;n<count;n++) stmt.run(`ses_${String(n).padStart(5,'0')}`,'title',root);
 const request={scope:{projectPath:root}}; const runtime={verifiedVersion:'1.19.5',env:{XDG_DATA_HOME:root}}; t.after(async()=>{try{db.close()}catch{} await rm(root,{recursive:true,force:true});}); return {root,file,db,request,runtime};
}
test('pagination binds revision and validates cursor',async t=>{
 const f=await databaseFixture(t,201); const first=await listSessions(f.request,f.runtime); assert.equal(first.entries.length,200); assert.ok(first.nextCursor); assert.equal(first.complete,false);

 for (const raw of [
   `{"revision":"bad","revision":"${first.sourceRevision}","offset":200}`,
   `{"revision":"${first.sourceRevision}","offset":0,"offset":200}`,
   `{"revision":{"nested":1,"nested":2},"revision":"${first.sourceRevision}","offset":200}`,
   `{"revision":"${first.sourceRevision}","\\u006fffset":0,"offset":200}`,
 ]) { const cursor=Buffer.from(raw).toString('base64url'); await assert.rejects(listSessions({...f.request,cursor},f.runtime),{code:'InvalidCursor'}); }
 const second=await listSessions({...f.request,cursor:first.nextCursor},f.runtime); assert.equal(second.entries.length,1);
 await assert.rejects(listSessions({...f.request,cursor:'garbage'},f.runtime),{code:'InvalidCursor'});
 f.db.exec("UPDATE session SET title='changed'"); await assert.rejects(listSessions({...f.request,cursor:first.nextCursor},f.runtime),{code:'SourceRevisionMismatch'});
});
test('missing and incompatible schema are explicit',async t=>{
 const f=await databaseFixture(t); f.db.exec('DROP TABLE session'); await assert.rejects(listSessions(f.request,f.runtime),{code:'UnsupportedMetadataSchema'});
 await assert.rejects(listSessions(f.request,{...f.runtime,env:{XDG_DATA_HOME:path.join(f.root,'missing')}}),{code:'MetadataMissing'});
});
test('WAL reads preserve all database and sidecar bytes and mtimes',async t=>{
 const f=await databaseFixture(t,2,true); const names=[f.file,f.file+'-wal']; const before=await Promise.all(names.map(async p=>[await readFile(p),(await stat(p)).mtimeMs]));
 const result=await listSessions(f.request,f.runtime); assert.equal(result.entries.length,2); const again=await listSessions(f.request,f.runtime); assert.equal(again.sourceRevision,result.sourceRevision);
 for(let i=0;i<names.length;i++){assert.deepEqual(await readFile(names[i]),before[i][0]);assert.equal((await stat(names[i])).mtimeMs,before[i][1]);}
});
import { symlink } from 'node:fs/promises';
import { validateResponse } from '../protocol.mjs';
test('project isolation, metadata only, bounded partial errors and envelope',async t=>{
 const f=await databaseFixture(t);const other=path.join(f.root,'other');await mkdir(other);
 f.db.prepare('INSERT INTO session(id,title,directory) VALUES (?,?,?)').run('ses_other','foreign',other);
 f.db.exec('CREATE TABLE message(secret TEXT,isvalid INTEGER,ctime INTEGER,mtime INTEGER)');f.db.exec("INSERT INTO message VALUES ('PRIVATE_BODY',1,0,0)");
 f.db.prepare('INSERT INTO session(id,title,directory) VALUES (?,?,?)').run('invalid','bad',f.root);
 const result=await listSessions(f.request,f.runtime);assert.equal(result.entries.length,1);assert.equal(result.complete,false);assert.equal(result.errors.length,1);assert.ok(!JSON.stringify(result).includes('PRIVATE_BODY'));
 const request={protocolVersion:1,requestId:'catalog',operation:'list-sessions',client:{kind:'opencode',configuredPath:'C:/fixture.exe'},scope:{workspaceId:'w',agentId:'a',projectPath:f.root}};
 assert.equal(validateResponse({protocolVersion:1,requestId:'catalog',operation:'list-sessions',scope:request.scope,ok:true,result},request).ok,true);
});
test('junction ancestors rejected and corrupt database sanitized',async t=>{
 const f=await databaseFixture(t);const link=path.join(f.root,'alias');await symlink(path.join(f.root,'opencode'),link,'junction');
 await assert.rejects(listSessions(f.request,{...f.runtime,env:{OPENCODE_DB:path.join(link,'opencode.db')}}),{code:'LinkedMetadata'});
 const bad=path.join(f.root,'corrupt.db');await (await import('node:fs/promises')).writeFile(bad,'PRIVATE_BODY');await assert.rejects(listSessions(f.request,{...f.runtime,env:{OPENCODE_DB:bad}}),{code:'ReadFailed',message:'ReadFailed'});
});
test('WAL result revision changes on committed metadata',async t=>{
 const f=await databaseFixture(t,1,true); const first=await listSessions(f.request,f.runtime); f.db.exec("UPDATE session SET title='latest WAL title'"); const latest=await listSessions(f.request,f.runtime); assert.equal(latest.entries[0].title,'latest WAL title');assert.notEqual(latest.sourceRevision,first.sourceRevision);
 await assert.rejects(listSessions({...f.request,sourceRevision:first.sourceRevision},f.runtime),{code:'SourceRevisionMismatch'});
});
test('strict cursor boundaries and bounded partial errors',async t=>{
 const f=await databaseFixture(t,201);const first=await listSessions(f.request,f.runtime);const encode=x=>Buffer.from(JSON.stringify(x)).toString('base64url');
 for(const value of [null,[],{}, {revision:first.sourceRevision,offset:0},{revision:first.sourceRevision,offset:400},{revision:first.sourceRevision,offset:200,extra:true},{revision:first.sourceRevision,offset:200.5}]) await assert.rejects(listSessions({...f.request,cursor:encode(value)},f.runtime),{code:'InvalidCursor'});
 const insert=f.db.prepare('INSERT INTO session(id,title,directory) VALUES (?,?,?)');for(let i=0;i<105;i++)insert.run('bad-'+i,'bad',f.root);
 const partial=await listSessions(f.request,f.runtime);assert.equal(partial.errors.length,101);assert.equal(partial.complete,false);assert.equal(partial.entries.length,200);
});
test('cancellation during metadata iteration',async t=>{
 const f=await databaseFixture(t,5);let checks=0;const signal={get aborted(){return ++checks>3;}};
 await assert.rejects(listSessions(f.request,{...f.runtime,signal}),{code:'Cancelled'});
});
