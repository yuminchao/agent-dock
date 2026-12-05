import test from 'node:test';
import assert from 'node:assert/strict';
import { probe } from '../clients/opencode.mjs';
test('PATH rejects relative entry', async () => { await assert.rejects(probe({ client: {} }, { env: { PATH: '.' } }), { code: 'ClientNotFound' }); });
import { mkdtemp, writeFile, rm } from 'node:fs/promises';
import path from 'node:path';
import os from 'node:os';
for (const version of ['1.17.11','1.19.5','9.0.0']) test(`native version ${version}`, async t=>{
 const root=await mkdtemp(path.join(os.tmpdir(),'中文 空格-'));t.after(()=>rm(root,{recursive:true,force:true}));const file=path.join(root,'opencode.exe');await writeFile(file,'');
 const result=await probe({client:{configuredPath:file}},{runProcess:async(_exe,args)=>({code:0,stdout:args[0]==='--version'?version:'opencode [project] start opencode tui --session'})});
 assert.equal(result.capabilities.resumeExact,version!=='9.0.0'); assert.equal(result.capabilities.identityEvents,false);
});
test('native timeout and cancellation sanitized',async t=>{
 const root=await mkdtemp(path.join(os.tmpdir(),'oc-entry-'));t.after(()=>rm(root,{recursive:true,force:true}));const file=path.join(root,'opencode.exe');await writeFile(file,'');
 for(const code of ['Timeout','Cancelled']) await assert.rejects(probe({client:{configuredPath:file}},{runProcess:async()=>{throw Object.assign(new Error('secret'),{code})}}),{code,message:code});
});
import { mkdir } from 'node:fs/promises';
test('official shim never executes cmd; unknown and oversized rejected',async t=>{
 const root=await mkdtemp(path.join(os.tmpdir(),'oc-shim-')); t.after(()=>rm(root,{recursive:true,force:true}));
 const file=path.join(root,'opencode.cmd');const native=path.join(root,'node_modules','opencode-ai','bin','opencode.exe');await mkdir(path.dirname(native),{recursive:true});await writeFile(native,'');await writeFile(file,'node_modules/opencode-ai/bin/opencode.exe');
 const calls=[];await probe({client:{configuredPath:file}},{runProcess:async(exe,args)=>{calls.push(exe);return {code:0,stdout:args[0]==='--version'?'1.19.5':'opencode [project] start tui --session'}}});assert.deepEqual(calls,[native,native]);
 for(const content of ['arbitrary command','x'.repeat(65537)]){await writeFile(file,content);await assert.rejects(probe({client:{configuredPath:file}}),{code:'UnsupportedClientEntry'});}
});
