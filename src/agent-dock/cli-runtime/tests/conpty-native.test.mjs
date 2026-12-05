import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs/promises';
import path from 'node:path';
import {spawn} from 'node:child_process';
import {createOwnedPlan,cleanupOwnedPlan} from '../common/resources.mjs';

for(const mode of ['quick','close'])test(`Win32 ConPTY runner ${mode}`,async()=>{
  const root=path.resolve(`obj/task8c3-conpty-${mode}-${Date.now()} 空格`); await fs.mkdir(root,{recursive:true});
  const request={operation:'prepare-new',requestId:'op',client:{kind:'codex',configuredPath:process.execPath},scope:{workspaceId:'w',agentId:'a',projectPath:root},session:{appSessionId:'s'},instance:{id:'i',generation:1},privateResourceDirectory:path.join(root,'private')};
  const metadata=path.join(root,'metadata.json');
  const plan=await createOwnedPlan(request,{version:'fixture',resolvedExecutable:process.execPath,argv:[new URL('./fixtures/conpty-child.mjs',import.meta.url).pathname.replace(/^\/(?=[A-Z]:)/,''),mode,'空 格','a"b'],cwd:root,mode:'new',allowedEnvironmentChanges:{FIXTURE_METADATA:metadata,FIXTURE_VALUE:'值 空格'}});
  const sentinel=path.join(request.privateResourceDirectory,'sentinel');await fs.writeFile(sentinel,'keep');
  const input=Buffer.from('ab\u007fc\r中文');await fs.writeFile(path.join(root,'input.bin'),input);
  const runner=new URL('../runner.mjs',import.meta.url).pathname.replace(/^\/(?=[A-Z]:)/,'');
  const command=`"${process.execPath}" "${runner}" --plan "${plan.planPath}" --id "${plan.launchPlanId}"`;
  const child=spawn(path.resolve('obj/task8c3-conpty-native.exe'),[command,path.join(root,'output.txt'),path.join(root,'input.bin'),mode],{stdio:['ignore','pipe','pipe']});
  const timeout=setTimeout(()=>child.kill(),30000);
  let output='';child.stdout.on('data',b=>output+=b);child.stderr.on('data',b=>output+=b);
  const code=await new Promise(resolve=>child.on('close',resolve));clearTimeout(timeout);await fs.writeFile(path.join(root,'host.txt'),output);
  assert.equal(code,0,output);const data=JSON.parse(await fs.readFile(metadata,'utf8'));
  assert.deepEqual(data.tty,[true,true,true]);assert.deepEqual(data.argv,['空 格','a"b']);assert.equal(data.cwd,root);assert.equal(data.env,'值 空格');
  assert.deepEqual(JSON.parse(await fs.readFile(metadata+'.input','utf8')),[...input]);
  const ids=await fs.readFile(path.join(root,'output.txt.processes'),'utf8');assert.equal(Number(ids.split(' ')[0]),data.ppid);assert.ok(ids.includes(`${data.pid} `));
  const terminal=await fs.readFile(path.join(root,'output.txt'),'utf8');assert.ok(terminal.includes('CLI_OUTPUT_中文'));assert.ok(!terminal.includes('launchPlanId'));assert.ok(!terminal.includes('Runner '));
  if(mode==='quick'){await assert.rejects(fs.stat(plan.planPath));await assert.rejects(fs.stat(path.join(request.privateResourceDirectory,'execution-receipt.json')));}
  else {
    try { await fs.stat(path.join(request.privateResourceDirectory,'owned-resources.json')); await cleanupOwnedPlan({...request,launchPlanId:plan.launchPlanId}); }
    catch(error) { if(error.code!=='ENOENT')throw error; }
    await assert.rejects(fs.stat(plan.planPath));await assert.rejects(fs.stat(path.join(request.privateResourceDirectory,'execution-receipt.json')));
  }
  assert.equal(await fs.readFile(sentinel,'utf8'),'keep');
});
