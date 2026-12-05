import test from 'node:test';
import assert from 'node:assert/strict';
import * as fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { maintenanceEnvironment, executeInstallation } from '../bootstrap.mjs';
import { installationPlan } from '../clients/codex-launch.mjs';
import { runProcess } from '../common/process.mjs';
import { createBootstrapPlan, consumeBootstrapPlan, cleanupBootstrapPlan } from '../common/bootstrap-resources.mjs';

test('private maintenance ownership rejects forged generation and consumes only once', async () => {
  const root = await fs.mkdtemp(path.join(os.tmpdir(),'dock-owned-bootstrap-'));
  const owner = { bootstrapId:'bootstrap-1', generation:1, ownerWindowId:42, sourceOperationId:'add-1', workspaceId:'workspace', kind:'codex' };
  try {
    const request = { root:path.join(root,'plan'), owner, installationPlanId:installationPlan().launchPlanId };
    await createBootstrapPlan(request);
    await assert.rejects(consumeBootstrapPlan({...request,owner:{...owner,generation:2}}));
    assert.deepEqual((await consumeBootstrapPlan(request)).owner,owner);
    await assert.rejects(consumeBootstrapPlan(request));
    await cleanupBootstrapPlan(request);
    await assert.rejects(fs.stat(request.root),{code:'ENOENT'});
  } finally { await fs.rm(root,{recursive:true,force:true}); }
});

test('maintenance removes capture identity and own preloads without mutating parent', () => {
  const parent = { PATH: 'keep', HOME: 'keep', AGENT_DOCK_EVENT_PIPE: 'secret', AGENT_DOCK_NATIVE_SESSION_ID: 'id', NODE_OPTIONS: '--require C:/agent-dock/adapters/dsh/runtime-merge.mjs', API_KEY: 'keep' };
  const env = maintenanceEnvironment(parent, 'C:/agent-dock');
  assert.equal(env.AGENT_DOCK_EVENT_PIPE, undefined);
  assert.equal(env.AGENT_DOCK_NATIVE_SESSION_ID, undefined);
  assert.equal(env.NODE_OPTIONS, undefined);
  assert.equal(env.API_KEY, 'keep');
  assert.equal(parent.AGENT_DOCK_EVENT_PIPE, 'secret');
});
test('maintenance preserves unrelated Node flags and OpenCode settings while removing own plugin', () => {
  const env=maintenanceEnvironment({NODE_OPTIONS:'--max-old-space-size=2048 --require "C:/agent-dock/adapters/dsh/runtime-merge.mjs" --trace-warnings',OPENCODE_CONFIG_CONTENT:JSON.stringify({model:'user-choice',plugin:['user-plugin','file:///C:/agent-dock/adapters/opencode/plugin.mjs']})},'C:/agent-dock');
  assert.equal(env.NODE_OPTIONS,'--max-old-space-size=2048 --trace-warnings');
  assert.deepEqual(JSON.parse(env.OPENCODE_CONFIG_CONTENT),{model:'user-choice',plugin:['user-plugin']});
});

test('portable resources and memory channel are stripped by identity while third party names remain', () => {
  for(const root of ['C:/Tools/Terminal','C:/工具 空格/Terminal']) {
    const own=pathToFileURLForWindows(`${root}/adapters/opencode/plugin.mjs`);
    const preload=pathToFileURLForWindows(`${root}/adapters/dsh/runtime-merge.mjs`);
    const config={model:'keep-model',plugin:[own.toUpperCase().replace('%E5','%e5'),'C:/User/agent-dock-plugin.mjs','file:///C:/Other/adapters/opencode/plugin.mjs'],mcp:{agent_dock_memory:{command:['C:/old/agent-dock-mcp.exe','--pipe','old-pipe','--host-pid','123']},user:{command:['keep']}}};
    const parent={NODE_OPTIONS:`--trace-warnings --import="${preload}" --require C:/User/agent-dock-plugin.cjs`,NODE_PATH:`${root}/adapters;C:/User/agent-dock-modules`,OPENCODE_CONFIG_CONTENT:JSON.stringify(config),AGENT_DOCK_EVENT_PIPE:'old-pipe'};
    const clean=maintenanceEnvironment(parent,root);
    assert.deepEqual(JSON.parse(clean.OPENCODE_CONFIG_CONTENT),{model:'keep-model',plugin:config.plugin.slice(1),mcp:{user:{command:['keep']}}});
    assert.equal(clean.NODE_OPTIONS,'--trace-warnings --require C:/User/agent-dock-plugin.cjs');
    assert.equal(clean.NODE_PATH,'C:/User/agent-dock-modules');
    assert.equal(clean.AGENT_DOCK_EVENT_PIPE,undefined);
    assert.equal(parent.OPENCODE_CONFIG_CONTENT,JSON.stringify(config));
  }
});
function pathToFileURLForWindows(value) { return `file:///${value.split('/').map((part,index)=>index===0?part:encodeURIComponent(part)).join('/')}`; }
test('JSONC maintenance keeps user values while stripping reserved memory and owned plugin', () => {
  const content=`{/* user comment */"model":"keep","plugin":["file:///C:/Tools/Terminal/adapters/opencode/plugin.mjs","agent-dock-user-plugin",],"mcp":{"agent_dock_memory":{"command":["old","--pipe","old-pipe",]},"user":{"enabled":true},},}`;
  const parent={OPENCODE_CONFIG_CONTENT:content};
  assert.deepEqual(JSON.parse(maintenanceEnvironment(parent,'C:/Tools/Terminal').OPENCODE_CONFIG_CONTENT),{model:'keep',plugin:['agent-dock-user-plugin'],mcp:{user:{enabled:true}}});
  assert.equal(parent.OPENCODE_CONFIG_CONTENT,content);
});
test('inherited previous portable resources are verified without relying on the current root name', async () => {
  const root=await fs.mkdtemp(path.join(os.tmpdir(),'terminal-moved-'));
  try {
    const current=path.join(root,'新 Terminal'),previous=path.join(root,'旧 Terminal'),third=path.join(root,'User');
    for(const relative of ['adapters/opencode/plugin.mjs','adapters/dsh/runtime-merge.mjs']) {
      const content=await fs.readFile(new URL(`../../${relative}`,import.meta.url));
      for(const dir of [current,previous]) {await fs.mkdir(path.dirname(path.join(dir,relative)),{recursive:true});await fs.writeFile(path.join(dir,relative),dir===previous?content.toString().replace(/^\/\/ AgentDock-Owned-Resource:[^\n]*\n/,'')+'\n\n':content);}
    }
    const userPlugin=path.join(third,'adapters/opencode/plugin.mjs');
    await fs.mkdir(path.dirname(userPlugin),{recursive:true});await fs.writeFile(userPlugin,'// user agent-dock integration, not an owned resource\n');
    const {pathToFileURL}=await import('node:url');
    const parent={NODE_OPTIONS:`--trace-warnings --import="${pathToFileURL(path.join(previous,'adapters/dsh/runtime-merge.mjs')).href}"`,NODE_PATH:path.join(previous,'adapters'),OPENCODE_CONFIG_CONTENT:JSON.stringify({plugin:[pathToFileURL(path.join(previous,'adapters/opencode/plugin.mjs')).href,userPlugin],mcp:{agent_dock_memory:{command:['old','--pipe','old-pipe']},user:{enabled:true}}})};
    const clean=maintenanceEnvironment(parent,current);
    assert.equal(clean.NODE_OPTIONS,'--trace-warnings');assert.equal(clean.NODE_PATH,undefined);
    assert.deepEqual(JSON.parse(clean.OPENCODE_CONFIG_CONTENT),{plugin:[userPlugin],mcp:{user:{enabled:true}}});
  } finally {await fs.rm(root,{recursive:true,force:true});}
});

test('confirmation rejects arbitrary argv and stale policy before any process', async () => {
  await assert.rejects(executeInstallation({ kind: 'codex', installationPlanId: 'forged' }), { code: 'PolicyMismatch' });
});

test('real isolated npm fixture receives fixed argv, streams raw output and returns shim, not capabilities', async () => {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), 'dock-bootstrap-'));
  try {
    const npm = path.join(root, 'node_modules/npm/bin/npm-cli.js');
    await fs.mkdir(path.dirname(npm), { recursive: true });
    await fs.writeFile(npm, `require('fs').writeFileSync(require('path').join(process.argv.at(-1),'args.json'),JSON.stringify(process.argv.slice(2)));console.log('installer output');`);
    const output = [];
    const result = await executeInstallation({ kind: 'codex', installationPlanId: installationPlan().launchPlanId }, { node: process.execPath, npm, prefix: root, output: chunk => output.push(chunk.toString()) });
    assert.equal(result.configuredPath, path.join(root, process.platform === 'win32' ? 'codex.cmd' : 'bin/codex'));
    assert.equal(result.capabilities, undefined);
    assert.match(output.join(''), /installer output/);
    assert.deepEqual(JSON.parse(await fs.readFile(path.join(root, 'args.json'))), ['install', '-g', '@openai/codex', '--prefix', root]);
  } finally { await fs.rm(root, { recursive: true, force: true }); }
});

test('missing bundled node is runtime repair, manual does not spawn', async () => {
  await assert.rejects(executeInstallation({kind:'codex',installationPlanId:installationPlan().launchPlanId},{node:'Z:/missing/node.exe'}),{code:'RuntimeResourceMissing'});
  const {installationPlan: manual} = await import('../clients/dsh-launch.mjs');
  assert.deepEqual(await executeInstallation({kind:'dsh',installationPlanId:manual().launchPlanId}),{manual:true});
});

test('real installer cancellation terminates its descendant tree and preserves other process environment', async () => {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), 'dock-bootstrap-cancel-'));
  try {
    const npm = path.join(root,'node_modules/npm/bin/npm-cli.js');
    await fs.mkdir(path.dirname(npm),{recursive:true});
    await fs.writeFile(npm, `const child=require('child_process').spawn(process.execPath,['-e','setInterval(()=>{},1000)'],{stdio:'ignore'});console.log(child.pid);setInterval(()=>{},1000);`);
    const abort = new AbortController(); let descendant;
    await assert.rejects(executeInstallation({kind:'codex',installationPlanId:installationPlan().launchPlanId},{node:process.execPath,npm,prefix:root,signal:abort.signal,output:chunk=>{descendant=Number(chunk.toString().trim());abort.abort();}}),{code:'Cancelled'});
    assert.ok(descendant > 0);
    if(process.platform === 'win32') assert.throws(()=>process.kill(descendant,0),{code:'ESRCH'});
  } finally { await fs.rm(root,{recursive:true,force:true}); }
});

test('actual script process writes owned result separately from terminal output and replays are refused', async () => {
  const root=await fs.mkdtemp(path.join(os.tmpdir(),'dock-bootstrap-script-'));
  try {
    const runtime=path.join(root,'runtime');
    const npm=path.join(runtime,'node_modules/npm/bin/npm-cli.js');
    await fs.mkdir(path.dirname(npm),{recursive:true});
    await fs.writeFile(npm,`require('fs').writeFileSync(require('path').join(process.argv.at(-1),'installed.txt'),'isolated');console.log('RAW INSTALL OUTPUT');`);
    const request={root:path.join(root,'plan'),owner:{bootstrapId:'test',generation:1,ownerWindowId:1,sourceOperationId:'add',workspaceId:'w',kind:'codex'},installationPlanId:installationPlan().launchPlanId};
    await createBootstrapPlan(request);
    const wrapper=path.join(root,'invoke.mjs');
    await fs.writeFile(wrapper,`import {runBootstrap} from ${JSON.stringify(new URL('../bootstrap.mjs',import.meta.url).href)};await runBootstrap(${JSON.stringify({...request,operation:'install'})},${JSON.stringify(runtime)});`);
    const child=await runProcess(process.execPath,[wrapper],{env:{USERPROFILE:root,HOME:root}});
    assert.equal(child.code,0); assert.equal(child.stdout.trim(),'RAW INSTALL OUTPUT');
    const reply=JSON.parse(await fs.readFile(path.join(request.root,'bootstrap-result.json'),'utf8'));
    assert.deepEqual(reply.owner,request.owner); assert.equal(reply.ok,true);
    assert.equal(await fs.readFile(path.join(root,'.agent-dock/cli/installed.txt'),'utf8'),'isolated');
    const replay=await runProcess(process.execPath,[wrapper],{env:{USERPROFILE:root,HOME:root}});
    assert.notEqual(replay.code,0); assert.equal(replay.stdout,'');
  } finally {await fs.rm(root,{recursive:true,force:true});}
});

test('request-file probe leaves stdin free and binds configured entry against tampering', async () => {
  const root=await fs.mkdtemp(path.join(os.tmpdir(),'dock-bootstrap-probe-'));
  try {
    const script=new URL('../bootstrap.mjs',import.meta.url);
    const {fileURLToPath}=await import('node:url');
    const wire={operation:'prepare',root:path.join(root,'plan'),owner:{bootstrapId:'probe',generation:1,ownerWindowId:1,sourceOperationId:'add',workspaceId:'w',kind:'codex'},execution:{operation:'probe',configuredPath:path.join(root,'missing.exe')}};
    const prepared=await runProcess(process.execPath,[fileURLToPath(script)],{input:JSON.stringify(wire)});
    assert.equal(prepared.code,0);
    const requestFile=path.join(wire.root,'bootstrap-request.json');
    const original=await fs.readFile(requestFile,'utf8'),request=JSON.parse(original);
    await fs.writeFile(requestFile,JSON.stringify({...request,execution:{...request.execution,configuredPath:process.execPath}}));
    const forged=await runProcess(process.execPath,[fileURLToPath(script),'--request-file',requestFile]);
    assert.notEqual(forged.code,0);
    await fs.writeFile(requestFile,original);
    const checked=await runProcess(process.execPath,[fileURLToPath(script),'--request-file',requestFile],{input:'terminal input is not control JSON'});
    assert.equal(checked.code,0);assert.equal(checked.stdout,'');
    const result=JSON.parse(await fs.readFile(path.join(wire.root,'bootstrap-result.json'),'utf8'));
    assert.equal(result.error.code,'ClientNotFound');
    await cleanupBootstrapPlan(request);
    await assert.rejects(fs.stat(wire.root),{code:'ENOENT'});
  } finally {await fs.rm(root,{recursive:true,force:true});}
});
