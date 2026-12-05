import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import path from 'node:path';
import os from 'node:os';
import { spawn } from 'node:child_process';
import { createOwnedPlan, cleanupOwnedPlan } from '../common/resources.mjs';
const runner = new URL('../runner.mjs', import.meta.url);
const inspect = new URL('../plan-inspect.mjs', import.meta.url);
async function setup(t, extra = {}) {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), 'runner-'));
  t.after(() => fs.rm(root, { recursive: true, force: true }));
  const request = { operation:'prepare-new', requestId:'op', client:{kind:'codex',configuredPath:process.execPath}, scope:{workspaceId:'w',agentId:'a',projectPath:root},session:{appSessionId:'s'},instance:{id:'i',generation:1},privateResourceDirectory:path.join(root,'private') };
  const launch = {version:'fixture-1',resolvedExecutable:process.execPath,argv:[new URL('./fixtures/runner-child.mjs',import.meta.url).pathname.replace(/^\/(?=[A-Z]:)/,''),'空 格','a"b'],cwd:root,mode:'new',allowedEnvironmentChanges:{RUNNER_EMPTY:'',runner_replace:'new'},allowedEnvironmentRemovals:['RUNNER_REMOVE'],...extra};
  const plan = await createOwnedPlan(request,launch);
  return {root,request,plan};
}
function run(script,args,input='',env={}) {
  const child=spawn(process.execPath,[script.pathname.replace(/^\/(?=[A-Z]:)/,''),...args],{env:{...process.env,...env},stdio:['pipe','pipe','pipe']});
  const out=[],err=[]; child.stdout.on('data',b=>out.push(b));child.stderr.on('data',b=>err.push(b)); child.stdin.on('error',()=>{});child.stdin.end(input);
  return new Promise(resolve=>child.on('close',(code,signal)=>resolve({code,signal,out:Buffer.concat(out).toString(),err:Buffer.concat(err).toString()})));
}
const args = p => ['--plan',p.planPath,'--id',p.launchPlanId];
test('runner preserves stdin bytes, argv, cwd, env and CLI exit code; cleans owned files only',async t=>{
  const f=await setup(t); await fs.writeFile(path.join(f.request.privateResourceDirectory,'sentinel'),'keep');
  const input=Buffer.from([0,255,10,13,65]);
  const result=await run(runner,args(f.plan),input,{RUNNER_REMOVE:'old',runner_remove:'alias',RUNNER_REPLACE:'old'});
  assert.equal(result.code,23,result.err); const body=JSON.parse(result.out);
  assert.deepEqual(body.input,[...input]);assert.deepEqual(body.argv,['空 格','a"b']);assert.equal(body.cwd,f.root);assert.equal(body.empty,'');assert.equal(body.replace,'new');assert.equal(body.removed,false);
  assert.equal(await fs.readFile(path.join(f.request.privateResourceDirectory,'sentinel'),'utf8'),'keep');
  await assert.rejects(fs.stat(f.plan.planPath));
});
test('inspect is read-only and rejects every owner identity drift',async t=>{
  const f=await setup(t);const query={...f.request,launchPlanId:f.plan.launchPlanId};
  const result=await run(inspect,[],JSON.stringify(query));assert.equal(result.code,0,result.err);assert.equal(JSON.parse(result.out).launchPlanId,f.plan.launchPlanId);assert.equal(JSON.parse(result.out).version,'fixture-1');
  await fs.stat(f.plan.planPath);await assert.rejects(fs.stat(path.join(f.request.privateResourceDirectory,'execution-receipt.json')));
  for(const [group,key,value] of [['client','kind','other'],['scope','workspaceId','other'],['session','appSessionId','other'],['instance','id','other'],['instance','generation',2]]){
    const bad=structuredClone(query);bad[group][key]=value;assert.notEqual((await run(inspect,[],JSON.stringify(bad))).code,0);
  }
});
test('runner rejects wrong id and invalid native launch shape without consumption',async t=>{
  const f=await setup(t,{argv:[42]});assert.notEqual((await run(runner,args(f.plan))).code,0);await fs.stat(f.plan.planPath);
  const g=await setup(t);assert.notEqual((await run(runner,['--plan',g.plan.planPath,'--id','wrong'])).code,0);await fs.stat(g.plan.planPath);
});
test('two concurrent runners launch one CLI only',async t=>{
  const f=await setup(t,{allowedEnvironmentChanges:{RUNNER_DELAY:'500'}});
  const results=await Promise.all([run(runner,args(f.plan)),run(runner,args(f.plan))]);assert.equal(results.filter(r=>r.code===23).length,1);assert.equal(results.filter(r=>r.out.length>0).length,1);
});

test('tampered resource and foreign receipt never execute or delete sentinel',async t=>{
  const f=await setup(t);const receipt=path.join(f.request.privateResourceDirectory,'execution-receipt.json');await fs.writeFile(receipt,'foreign');
  const result=await run(runner,args(f.plan));assert.notEqual(result.code,0);assert.equal(result.out,'');assert.equal(await fs.readFile(receipt,'utf8'),'foreign');await fs.stat(f.plan.planPath);
  const g=await setup(t);await fs.appendFile(g.plan.planPath,' ');assert.notEqual((await run(runner,args(g.plan))).code,0);await fs.stat(g.plan.planPath);
});
test('POSIX signal cleanup; Windows interrupted runner supports owned discard',async t=>{
  const f=await setup(t,{allowedEnvironmentChanges:{RUNNER_DELAY:process.platform==='win32'?'100':'30000'}});
  const child=spawn(process.execPath,[runner.pathname.replace(/^\/(?=[A-Z]:)/,''),...args(f.plan)],{stdio:['pipe','pipe','pipe']});child.stdin.end();
  const exited=new Promise(resolve=>child.on('close',(code,signal)=>resolve({code,signal})));
  const receipt=path.join(f.request.privateResourceDirectory,'execution-receipt.json');
  for(let i=0;i<100;i++){try{await fs.stat(receipt);break;}catch{await new Promise(resolve=>setTimeout(resolve,20));}}
  if(process.platform==='win32'){
    // Windows kill 强制终止不投递 Node 信号；通过受控子 CLI 的自然退出覆盖清理，真实 ConPTY 关闭由8C验证。
    child.kill();await exited;
    await cleanupOwnedPlan({...f.request,launchPlanId:f.plan.launchPlanId});
  }else{
    child.kill('SIGTERM');const result=await exited;assert.ok(result.signal==='SIGTERM'||result.code===143);await assert.rejects(fs.stat(f.plan.planPath));
  }
});

test('native executable, cwd, env and mode shapes reject before consuming',async t=>{
  for(const extra of [{resolvedExecutable:'relative'},{resolvedExecutable:os.tmpdir()},{cwd:'relative'},{allowedEnvironmentChanges:{X:42}},{mode:'unknown'}]){
    const f=await setup(t,extra);const result=await run(runner,args(f.plan));assert.equal(result.code,1);assert.equal(result.out,'');assert.equal(result.err,'Runner launch validation failed.\n');await fs.stat(f.plan.planPath);await assert.rejects(fs.stat(path.join(f.request.privateResourceDirectory,'execution-receipt.json')));
  }
});
test('environment construction preserves source and removes all case aliases',async()=>{
  const {launchEnvironment}=await import('../common/launch-plan.mjs');const source={KEEP:'yes',DROP:'x',drop:'y',REPLACE:'x',replace:'y'};
  const result=launchEnvironment({allowedEnvironmentRemovals:['DROP'],allowedEnvironmentChanges:{replace:'',NEW:'n'}},source);
  assert.deepEqual(source,{KEEP:'yes',DROP:'x',drop:'y',REPLACE:'x',replace:'y'});assert.deepEqual(result,{KEEP:'yes',replace:'',NEW:'n'});
});

function bounded(script,argv,input) {
  return new Promise((resolve,reject)=>{
    const child=spawn(process.execPath,[script.pathname.replace(/^\/(?=[A-Z]:)/,''),...argv],{stdio:['pipe','pipe','pipe']});const err=[];child.stderr.on('data',b=>err.push(b));child.stdin.on('error',()=>{});child.stdin.end(input);
    const timer=setTimeout(()=>{child.kill();reject(new Error('Malformed JSON subprocess exceeded 1500ms'));},1500);
    child.on('close',code=>{clearTimeout(timer);resolve({code,err:Buffer.concat(err).toString()});});
  });
}
test('malformed inspect stdin fails within bounded subprocess lifetime',async()=>{
  const input=await bounded(inspect,[],'[');assert.equal(input.code,1);assert.equal(input.err,'Plan inspection failed.\n');
});
test('malformed disk plan and manifest fail within bounded subprocess lifetime',async t=>{
  for(const filename of ['launch-plan.json','owned-resources.json']){
    const f=await setup(t);await fs.writeFile(path.join(f.request.privateResourceDirectory,filename),'[');
    const disk=await bounded(runner,args(f.plan),'');assert.equal(disk.code,1);assert.equal(disk.err,'Runner launch validation failed.\n');
  }
});
