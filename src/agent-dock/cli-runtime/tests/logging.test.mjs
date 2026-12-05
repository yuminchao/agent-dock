import test from 'node:test';
import assert from 'node:assert/strict';
import * as fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { spawn, spawnSync } from 'node:child_process';
import { createLogger } from '../common/logging.mjs';

function fixture(t, config) {
  const root=fs.mkdtempSync(path.join(os.tmpdir(),'agent-dock-logging-'));
  t.after(()=>fs.rmSync(root,{recursive:true,force:true}));
  if(config!==undefined)fs.writeFileSync(path.join(root,'config.ini'),config);
  const diagnostics=[];
  const logger=createLogger({root,now:()=>new Date('2026-11-24T01:02:03.000Z'),diagnostic:line=>diagnostics.push(line)});
  const read=()=>fs.readFileSync(path.join(root,'logs','agent-dock.log'),'utf8');
  return {root,logger,read,diagnostics};
}
test('missing configuration creates defaults and debug records all severities',t=>{
  const {root,logger,read}=fixture(t);
  for(const level of ['debug','warn','error'])logger[level]('request_complete',{operation:'probe',durationMs:12});
  assert.match(fs.readFileSync(path.join(root,'config.ini'),'utf8'),/\[logging\]\s+level=debug/);
  assert.equal(read().trim().split('\n').length,3);
  assert.match(read(),/2026-11-24T01:02:03.000Z \[debug\] pid=\d+ \[cli-runtime\] request_complete/);
});
for(const [level,count] of [['debug',3],['warn',2],['error',1]])test(`INI accepts BOM/case/whitespace and filters ${level}`,t=>{
  const config=`\uFEFF [ LOGGING ] \r\n LeVeL = ${level.toUpperCase()} \r\n`;
  const {root,logger,read}=fixture(t,config);
  for(const severity of ['debug','warn','error'])logger[severity]('request_complete');
  assert.equal(read().trim().split('\n').length,count);
  assert.equal(fs.readFileSync(path.join(root,'config.ini'),'utf8'),config);
});
test('invalid level falls back to debug and emits fixed warning',t=>{
  const {logger,read}=fixture(t,'[logging]\nlevel=secret-invalid');
  logger.debug('request_complete');
  assert.match(read(),/\[warn\].*logging_config_invalid/);
  assert.match(read(),/\[debug\].*request_complete/);
  assert.doesNotMatch(read(),/secret-invalid/);
});
test('records remain single line, bounded, and omit arbitrary sensitive fields',t=>{
  const {logger,read}=fixture(t);
  logger.error('request_complete',{requestId:'a\n\r'.repeat(10000),body:'SECRET',token:'SECRET',argv:'SECRET',code:'untrusted SECRET'});
  const output=read();
  assert.equal(output.trim().split('\n').length,1);
  assert.ok(Buffer.byteLength(output)<=8192);
  assert.doesNotMatch(output,/SECRET/);
});
test('write failure never throws and diagnoses only once',t=>{
  const {root,logger,diagnostics}=fixture(t);
  fs.writeFileSync(path.join(root,'logs'),'blocked');
  assert.doesNotThrow(()=>{logger.debug('request_complete');logger.error('request_complete');});
  assert.equal(diagnostics.length,1);
});
test('configuration is a process-start snapshot until logger is recreated',t=>{
  const {root,logger,read}=fixture(t,'[logging]\nlevel=error\n');
  fs.writeFileSync(path.join(root,'config.ini'),'[logging]\nlevel=debug\n');
  logger.debug('request_received');
  assert.equal(fs.existsSync(path.join(root,'logs')),false);
  const restarted=createLogger({root,now:()=>new Date('2026-11-24T01:02:03.000Z')});
  restarted.debug('request_received');
  assert.match(read(),/request_received/);
});
test('published layout resolves executable root and keeps stdout protocol clean regardless of cwd',t=>{
  const root=fs.mkdtempSync(path.join(os.tmpdir(),'agent-dock-layout-'));
  t.after(()=>fs.rmSync(root,{recursive:true,force:true}));
  const common=path.join(root,'cli-runtime','common');fs.mkdirSync(common,{recursive:true});
  fs.copyFileSync(new URL('../common/logging.mjs',import.meta.url),path.join(common,'logging.mjs'));
  fs.writeFileSync(path.join(root,'cli-runtime','fixture.mjs'),"import { logger } from './common/logging.mjs';logger.debug('request_complete');process.stdout.write(JSON.stringify({ok:true}));");
  const result=spawnSync(process.execPath,[path.join(root,'cli-runtime','fixture.mjs')],{cwd:os.tmpdir(),encoding:'utf8',env:{...process.env,AGENT_DOCK_ROOT:'ignored'}});
  assert.equal(result.status,0);assert.equal(result.stdout,'{"ok":true}');assert.equal(result.stderr,'');
  assert.ok(fs.existsSync(path.join(root,'config.ini')));
  assert.deepEqual(fs.readdirSync(path.join(root,'logs')),['agent-dock.log']);
});

test('concurrent CLI processes append complete records to one log',async t=>{
  const {root,read}=fixture(t);
  const quote=JSON.stringify;
  const moduleUrl=new URL('../common/logging.mjs',import.meta.url).href;
  const source=`import {createLogger} from ${quote(moduleUrl)};
    const logger=createLogger({root:${quote(root)}});
    for(let i=0;i<100;i++)logger.debug('request_complete',{requestId:String(i)});`;
  await Promise.all(Array.from({length:6},()=>new Promise((resolve,reject)=>{
    const child=spawn(process.execPath,['--input-type=module','-e',source],{stdio:'ignore'});
    child.once('error',reject);
    child.once('close',code=>code===0?resolve():reject(Error(`Logger exited with ${code}`)));
  })));
  const records=read().trim().split('\n');
  assert.equal(records.length,600);
  assert.deepEqual(fs.readdirSync(path.join(root,'logs')),['agent-dock.log']);
  const unique=new Set(records.map(line=>{
    const match=line.match(/pid=(\d+) \[cli-runtime\] request_complete (.+)$/);
    assert.ok(match,line);
    return `${match[1]}:${JSON.parse(match[2]).requestId}`;
  }));
  assert.equal(unique.size,600);
});
