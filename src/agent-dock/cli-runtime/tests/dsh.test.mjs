import test from 'node:test';
import assert from 'node:assert/strict';
import {installationPlan} from '../clients/dsh-launch.mjs';
test('固定只读安装策略',()=>assert.equal(installationPlan().strategy.scope,'user'));
import * as fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import {zstdCompressSync} from 'node:zlib';
import {prepare,cleanupPlan} from '../clients/dsh-launch.mjs';
import {readOwnedPlan} from '../common/resources.mjs';
for(const id of [undefined,'session-abc-123','main-session-abc-123'])test(`真实固定入口准备清理 ${id}`,async t=>{
 const dir=await fs.mkdtemp(path.join(os.tmpdir(),'dsh 中文 space-'));t.after(()=>fs.rm(dir,{recursive:true,force:true}));
 const req={requestId:'r',operation:id?'prepare-resume':'prepare-new',client:{kind:'dsh',configuredPath:'C:/Users/NUC/.codex/deps/agent-dock-dsh-tui/dsh.cmd'},scope:{workspaceId:'w',agentId:'a',projectPath:dir},session:{appSessionId:'s',...(id?{nativeSessionId:id}:{})},instance:{id:'i',generation:1},privateResourceDirectory:path.join(dir,'private'),hostIntegration:{eventPipe:'\\\\.\\pipe\\agent-dock-test',hostPid:12}};
 const {resolveEntry}=await import('../clients/dsh.mjs');const e=await resolveEntry(req.client.configuredPath);e.env={...e.env,DSH_HOME:dir};
 const {probe}=await import('../clients/dsh.mjs');const verified=await probe(req);const runtime={probe:async()=>verified,resolveEntry:async()=>e,env:{AGENT_DOCK_NATIVE_SESSION_ID:'inherited'}};
 for(const bad of ['abc','session-../x','session-a\n','session-a/b'])await assert.rejects(prepare({...req,operation:'prepare-resume',session:{appSessionId:'s',nativeSessionId:bad}},runtime),{code:'InvalidNativeSessionId'});
 if(id){
  const sessionDir=path.join(dir,'sessions','group',id);
  await fs.mkdir(sessionDir,{recursive:true});
  await assert.rejects(prepare(req,runtime),{code:'NativeSessionNotFound'});
  const otherProject=path.join(dir,'other-project');
  await fs.mkdir(otherProject);
  const sessionFile=path.join(sessionDir,'session.v3.jsonl.zstd');
  const writeHeader=cwd=>fs.writeFile(sessionFile,zstdCompressSync(Buffer.from(JSON.stringify({type:'session',version:3,id,cwd,createdAt:42})+'\n')));
  await writeHeader(otherProject);
  await assert.rejects(prepare(req,runtime),{code:'NativeSessionNotFound'});
  await assert.rejects(fs.stat(req.privateResourceDirectory),{code:'ENOENT'});
  await writeHeader(dir);
 }
 await assert.rejects(prepare(req,{...runtime,runProcess:async()=>({code:1})}),{code:'InvalidConfig'});
 await fs.writeFile(path.join(dir,'config.yaml'),`- insert:
    - id: personal
      name: personal-plugin
      config:
        token: !!js process.env.TEST_SECRET
`);
 const result=await prepare(req,runtime),owned={...req,launchPlanId:result.launchPlanId},plan=await readOwnedPlan(owned);
 assert.equal(plan.allowedEnvironmentChanges.DSH_HOME,dir);assert.equal(plan.argv.includes('--profile'),false);assert.equal(plan.expectedNativeSessionId,id);
 const yaml=await fs.readFile(path.join(dir,'private/config.yaml'),'utf8');assert.match(yaml,/agent-dock-dsh-source/);assert.match(yaml,/!!js/);assert.match(yaml,/personal-plugin/);
 assert.deepEqual((await fs.readdir(path.join(dir,'private'))).sort(),['config.yaml','launch-plan.json','owned-resources.json']);
 await cleanupPlan({...owned,operation:'cleanup-plan'});await assert.rejects(fs.stat(req.privateResourceDirectory));
});



import {createClientHandler,dispatch} from '../driver.mjs';
import {validateResponse} from '../protocol.mjs';
import {runProcess} from '../common/process.mjs';
import * as adapter from '../clients/dsh.mjs';
test('memory、协议包络、失败静默与查询只读',async t=>{
 const dir=await fs.mkdtemp(path.join(os.tmpdir(),'dsh-verify-'));t.after(()=>fs.rm(dir,{recursive:true,force:true}));
 const req={protocolVersion:1,requestId:'r',operation:'prepare-new',client:{kind:'dsh',configuredPath:'C:/Users/NUC/.codex/deps/agent-dock-dsh-tui/dsh.cmd'},scope:{workspaceId:'w',agentId:'a',projectPath:dir},session:{appSessionId:'s'},instance:{id:'i',generation:1},privateResourceDirectory:path.join(dir,'private'),hostIntegration:{eventPipe:'\\\\.\\pipe\\agent-dock-test',memoryPipe:'\\\\.\\pipe\\agent-dock-memory',hostPid:123}};
 const e=await adapter.resolveEntry(req.client.configuredPath);e.env={...e.env,DSH_HOME:dir};
 const verified=await adapter.probe(req),root=path.join(dir,'application');await fs.mkdir(path.join(root,'adapters/dsh'),{recursive:true});
 for(const name of ['runtime-merge.mjs','source-plugin.mjs'])await fs.copyFile(path.resolve('src/agent-dock/adapters/dsh',name),path.join(root,'adapters/dsh',name));
 const runtime={applicationRoot:root,resolveEntry:async()=>e,probe:async()=>verified};
 await assert.rejects(prepare(req,runtime),{code:'RuntimeResourceMissing'});
 await fs.writeFile(path.join(root,'agent-dock-mcp.exe'),'fixture');
 for(const code of ['Cancelled','Timeout'])await assert.rejects(prepare(req,{...runtime,runProcess:async()=>{throw Object.assign(Error(code),{code});}}),{code});
 const handler=createClientHandler(adapter,runtime),adapters={dsh:handler};
 const reply=await dispatch(req,adapters);assert.equal(reply.ok,true,JSON.stringify(reply));assert.equal(validateResponse(reply,req).ok,true);
 const owned={...req,launchPlanId:reply.result.launchPlanId},plan=await readOwnedPlan(owned),yaml=await fs.readFile(path.join(dir,'private/config.yaml'),'utf8');
 assert.match(yaml,/agent-dock-memory/);assert.match(yaml,/agent_dock_memory/);assert.match(yaml,/--host-pid/);assert.match(yaml,/'123'/);assert.match(yaml,/--pipe/);assert.match(yaml,/agent-dock-mcp.exe/);assert.equal(plan.allowedEnvironmentChanges.AGENT_DOCK_EVENT_PIPE,req.hostIntegration.eventPipe);
 const cleanup={...owned,operation:'cleanup-plan'};const cleaned=await dispatch(cleanup,adapters);assert.equal(cleaned.ok,true);assert.equal(validateResponse(cleaned,cleanup).ok,true);
 const install={...req,operation:'installation-plan'};delete install.instance;delete install.session;
 const before=await fs.readdir(dir);const installed=await dispatch(install,adapters);assert.equal(installed.ok,true,JSON.stringify(installed));assert.equal(validateResponse(installed,install).ok,true);assert.deepEqual(installationPlan(),installationPlan());assert.deepEqual(await fs.readdir(dir),before);
 await fs.writeFile(path.join(dir,'config.yaml'),'SECRET_SENTINEL: [malformed');
 const failure=await runProcess(e.resolvedExecutable,[path.join(root,'adapters/dsh/runtime-merge.mjs'),'--agent-dock-prepare',e.prefix[0]],{env:e.env,input:'[]'});
 assert.equal(failure.code,1);assert.equal(failure.stdout,'');assert.doesNotMatch(failure.stderr,/SECRET_SENTINEL|malformed|config.yaml/);
 const failed=await dispatch({...req,hostIntegration:{eventPipe:req.hostIntegration.eventPipe,hostPid:123}},adapters);assert.equal(failed.error.code,'InvalidConfig');assert.doesNotMatch(JSON.stringify(failed),/SECRET_SENTINEL|malformed/);
 assert.equal((await fs.readdir(dir)).includes('private'),false);
});

