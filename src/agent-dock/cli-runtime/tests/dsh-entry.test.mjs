import test from 'node:test';
import assert from 'node:assert/strict';
import { probe } from '../clients/dsh.mjs';
test('unknown entry fails closed', async()=>{await assert.rejects(probe({client:{configuredPath:process.execPath}}), {code:'UnsupportedClientEntry'});});
import {mkdtemp,mkdir,readFile,writeFile,rm} from 'node:fs/promises';
import {join,dirname} from 'node:path';
import {tmpdir} from 'node:os';
import {resolveEntry} from '../clients/dsh.mjs';
const launcher='C:/Users/NUC/.codex/deps/agent-dock-dsh-tui/dsh.cmd';
const sha='5329bef04d71e003ce07dd978d84dc2c4ab0795b';
test('fixed launcher PATH persists original entry; isolated home and argv; malformed shim fails closed',async()=>{
 const root=await mkdtemp(join(tmpdir(),'dsh-entry-'));try{
 const entry=join(root,'dsh.cmd'),bin=join(root,`deepseek-harness-${sha}/apps/cli/lib/bin.js`);await mkdir(dirname(bin),{recursive:true});await writeFile(bin,'');await writeFile(join(dirname(bin),'../package.json'),JSON.stringify({name:'@deepseek-ai/dsh',version:'0.0.1'}));await writeFile(entry,await readFile(launcher));
 const calls=[];const runtime={env:{PATH:'.;'+root,DSH_HOME:'incorrect'},runProcess:async(exe,args,opts)=>{calls.push({exe,args,opts});return {code:0,stdout:args.at(-1)==='--version'?'0.0.1':'Run dsh with no arguments to start a session --resume <id> --config <path>'};}};
 const result=await probe({client:{configuredPath:''}},runtime);assert.equal(result.configuredPath,entry);assert.equal(result.resolvedExecutable,process.execPath);assert.equal(result.capabilities.resumeExact,true);assert.deepEqual(Object.keys(result).sort(),['capabilities','configuredPath','resolvedExecutable','version']);assert.equal(calls[0].opts.env.DSH_HOME,join(root,'home'));assert.deepEqual(calls[0].args,[bin,'--version']);assert.equal((await probe({client:{configuredPath:result.configuredPath}},runtime)).configuredPath,entry);
 await writeFile(entry,(await readFile(launcher,'utf8'))+'\necho BAD');await assert.rejects(resolveEntry(entry),{code:'UnsupportedClientEntry'});
 await writeFile(entry,await readFile(launcher));await rm(join(dirname(bin),'../package.json'));await assert.rejects(resolveEntry(entry),{code:'UnsupportedClientEntry'});
 }finally{await rm(root,{recursive:true,force:true});}
});
test('pre-cancelled probe never executes',async()=>{await assert.rejects(probe({client:{configuredPath:launcher},signal:AbortSignal.abort()},{runProcess:()=>{throw Error('must not run');}}),{code:'Cancelled'});});

test('automatic detection skips unsupported npm DSH and finds a supported launcher later on PATH',async t=>{
 const root=await mkdtemp(join(tmpdir(),'dsh-mixed-path-'));
 t.after(()=>rm(root,{recursive:true,force:true}));
 const npm=join(root,'npm'), fixed=join(root,'.codex','deps','agent-dock-dsh-tui');
 const npmEntry=join(npm,'dsh.cmd'), fixedEntry=join(fixed,'dsh.cmd');
 const npmBin=join(npm,'node_modules/@deepseek-ai/dsh/lib/bin.js');
 const fixedBin=join(fixed,`deepseek-harness-${sha}/apps/cli/lib/bin.js`);
 for(const [bin,version] of [[npmBin,'0.1.5-rc.3'],[fixedBin,'0.0.1']]){
  await mkdir(dirname(bin),{recursive:true});
  await writeFile(bin,'');
  await writeFile(join(dirname(bin),'../package.json'),JSON.stringify({name:'@deepseek-ai/dsh',version,bin:{dsh:'lib/bin.js'}}));
 }
 await writeFile(npmEntry,'@ECHO off\n"%_prog%" "%dp0%\\node_modules\\@deepseek-ai\\dsh\\lib\\bin.js" %*\n');
 await writeFile(fixedEntry,await readFile(launcher));
 const delimiter=process.platform==='win32'?';':':';
 assert.equal((await resolveEntry('',{PATH:[npm,fixed].join(delimiter)})).configuredPath,fixedEntry);
 await assert.rejects(resolveEntry('',{PATH:npm}),{code:'UnsupportedVersion'});
 assert.equal((await resolveEntry('',{PATH:npm,USERPROFILE:root})).configuredPath,fixedEntry);
 await assert.rejects(resolveEntry(npmEntry,{PATH:fixed,USERPROFILE:root}),{code:'UnsupportedVersion'});
});
