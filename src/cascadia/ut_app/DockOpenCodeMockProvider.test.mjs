import test from 'node:test';
import {spawnSync} from 'node:child_process';
import assert from 'node:assert/strict';
import {mkdtempSync, readFileSync, writeFileSync, mkdirSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import path from 'node:path';
import {createRequire} from 'node:module';
import * as harness from './DockOpenCodeMockProvider.mjs';

const headless = process.env.DOCK_XTERM_HEADLESS;

test('isolates Windows and npm paths and drops inherited config, auth and proxies', () => {
 const root=mkdtempSync(path.join(tmpdir(),'dock-isolation-test-'));
 try {
  const env=harness.createIsolatedEnvironment(root,{PATH:'system',APPDATA:'real',LOCALAPPDATA:'real',NPM_CONFIG_CACHE:'real',npm_config_globalconfig:'real',OPENCODE_AUTH_JSON:'secret',OPENAI_API_KEY:'secret',HTTP_PROXY:'remote',NODE_OPTIONS:'--require evil',OPENCODE_CONFIG_DIR:'real'});
  for(const key of ['HOME','USERPROFILE','APPDATA','LOCALAPPDATA','XDG_CONFIG_HOME','XDG_DATA_HOME','XDG_CACHE_HOME','XDG_STATE_HOME','npm_config_prefix','npm_config_cache','npm_config_globalconfig','npm_config_userconfig']) assert.ok(env[key].startsWith(root+path.sep),key);
  assert.equal(readFileSync(env.npm_config_userconfig,'utf8'),'');
  assert.equal(readFileSync(env.npm_config_globalconfig,'utf8'),'');
  assert.equal(readFileSync(path.join(root,'work','.npmrc'),'utf8'),'');
  for(const key of ['OPENCODE_AUTH_JSON','OPENAI_API_KEY','HTTP_PROXY','NODE_OPTIONS','OPENCODE_CONFIG_DIR','NPM_CONFIG_CACHE']) assert.equal(env[key],undefined,key);
  assert.equal(env.OPENCODE_DISABLE_AUTOUPDATE,'true');
  assert.equal(env.OPENCODE_DISABLE_DEFAULT_PLUGINS,'true');
  assert.equal(env.OPENCODE_DISABLE_MODELS_FETCH,'true');
  assert.equal(env.npm_config_offline,'true');
  assert.equal(env.npm_config_registry,'http://127.0.0.1:9/');
 } finally {rmSync(root,{recursive:true,force:true});}
});

test('hash snapshot detects changed and additional global installation files', () => {
 const root=mkdtempSync(path.join(tmpdir(),'dock-hash-test-'));
 try {
  mkdirSync(path.join(root,'bin'));writeFileSync(path.join(root,'bin','opencode.exe'),'fixed');
  const before=harness.snapshotInstallation([root]);
  assert.deepEqual(harness.snapshotInstallation([root]),before);
  writeFileSync(path.join(root,'bin','opencode.exe'),'changed');
  assert.notDeepEqual(harness.snapshotInstallation([root]),before);
  writeFileSync(path.join(root,'extra'),'added');assert.equal(Object.keys(harness.snapshotInstallation([root])).length,2);
 } finally {rmSync(root,{recursive:true,force:true});}
});

test('unknown, update and permission screens never authorize input', () => {
 for(const screen of ['', 'Loading...', 'Update Available\nConfirm', 'Permission required\nAllow once', 'Ask anything\nlocal/mock\ntab agents ctrl+p commands\nConfirm']) assert.notEqual(harness.decideScreen(screen),'ready');
 assert.equal(harness.decideScreen('Update Available\nConfirm'),'abort');
 assert.equal(harness.decideScreen('Permission required\nAllow once'),'abort');
 assert.equal(harness.decideScreen('Ask anything\nlocal/mock\ntab agents ctrl+p commands'),'wait');
});

test('VT decision uses visible cells after fragmented updates and erased popups', async () => {
 assert.ok(headless,'set DOCK_XTERM_HEADLESS to installed @xterm/headless package');
 const {Terminal}=createRequire(import.meta.url)(headless);
 const terminal=new Terminal({cols:120,rows:40,allowProposedApi:true});
 try {
  const write=data=>new Promise(resolve=>terminal.write(data,resolve));
  await write('\x1b[?1049hUpdate Avail');await write('able\r\nConfirm');
  assert.equal(harness.decideScreen(harness.visibleScreen(terminal)),'abort');
  await write('\x1b[2J\x1b[HAsk anything\r\nlocal/mock\r\ntab agents ctrl+p commands');
  assert.equal(harness.decideScreen(harness.visibleScreen(terminal)),'wait');
  await write('\x1b[2J\x1b[HLoading...');
  assert.equal(harness.decideScreen(harness.visibleScreen(terminal)),'wait');
 } finally {terminal.dispose();}
});


test('actual Node child receives isolated environment without inherited secrets', () => {
 const root=mkdtempSync(path.join(tmpdir(),'dock-child-test-'));
 try {
  const env=harness.createIsolatedEnvironment(root,{...process.env,OPENAI_API_KEY:'do-not-inherit',OPENCODE_CONFIG:'real-user-config'});
  const child=spawnSync(process.execPath,['-e','process.stdout.write(JSON.stringify(process.env))'],{env,cwd:path.join(root,'work'),encoding:'utf8',windowsHide:true});
  assert.equal(child.status,0,child.stderr);
  const actual=JSON.parse(child.stdout);
  assert.equal(actual.OPENAI_API_KEY,undefined);
  assert.equal(actual.OPENCODE_CONFIG,undefined);
  assert.equal(actual.APPDATA,path.join(root,'appdata'));
  assert.equal(actual.LOCALAPPDATA,path.join(root,'localappdata'));
  assert.equal(actual.npm_config_globalconfig,path.join(root,'npm','npmrc'));
  assert.equal(actual.OPENCODE_DISABLE_AUTOUPDATE,'true');
 } finally {rmSync(root,{recursive:true,force:true});}
});

test('CLI prompt is submitted only at new-session launch; resume has no keyboard prompt', () => {
 assert.deepEqual(harness.launchArguments(null,'unique prompt'),['--prompt','unique prompt']);
 assert.deepEqual(harness.launchArguments('ses_fixture','unique prompt'),['--session','ses_fixture']);
});

test('screens are observation-only, including the formerly ready template', () => {
 assert.equal(harness.decideScreen('Ask anything\nlocal/mock\ntab agents ctrl+p commands'),'wait');
});



test('completion requires the unique loopback request and completed SDK assistant frame', () => {
 const prompt='unique-fixture';
 const frame={event:{message:{info:{role:'assistant',sessionID:'ses_expected',time:{completed:1}},parts:[{text:'LOCAL_TUI_OK'}]}}};
 const requests=[{messages:[{role:'user',content:prompt}]}];
 assert.equal(harness.hasCompletionEvidence([frame],requests,prompt,'ses_expected'),true);
 assert.equal(harness.hasCompletionEvidence([frame],[],prompt,'ses_expected'),false);
 assert.equal(harness.hasCompletionEvidence([],requests,prompt,'ses_expected'),false);
 assert.equal(harness.hasCompletionEvidence([frame],requests,'other','ses_expected'),false);
 assert.equal(harness.hasCompletionEvidence([frame],requests,prompt,'ses_wrong'),false);
});

test('resume requires exact SDK opening metadata and rendered fixture, never any event', () => {
 const native='ses_expected',directory='isolated-work',prompt='unique-fixture';
 const frame={protocol:'agent-dock-opencode-plugin-v1',event:{source_version:'1.17.11',request:'opening',native_event:{type:'session.bound',properties:{info:{id:native,version:'1.17.11',directory,title:'LOCAL_TUI_OK'}}}}};
 const screen=prompt+'\nLOCAL_TUI_OK\nBuild · Mock';
 assert.equal(harness.hasResumeEvidence([frame],native,directory,prompt,screen),true);
 for(const frames of [[],[{event:{native_event:{type:'message.updated'}}}]]) assert.equal(harness.hasResumeEvidence(frames,native,directory,prompt,screen),false);
 assert.equal(harness.hasResumeEvidence([frame],'ses_wrong',directory,prompt,screen),false);
 assert.equal(harness.hasResumeEvidence([frame],native,'wrong-work',prompt,screen),false);
 assert.equal(harness.hasResumeEvidence([frame],native,directory,prompt,''),false);
 assert.equal(harness.hasResumeEvidence([frame],native,directory,'wrong-nonce',screen),false);
});

test('exit lifecycle records undefined codes as exited, never as still running', () => {
 const lifecycle=harness.createChildLifecycle(123,'fixed.exe',456);
 assert.equal(lifecycle.exited,false);
 lifecycle.onExit({exitCode:undefined});
 assert.equal(lifecycle.exited,true);
 assert.equal(lifecycle.exitCode,null);
 assert.equal(lifecycle.pid,123);
 assert.equal(lifecycle.parentPid,456);
 assert.ok(lifecycle.exitObservedAt);
});
