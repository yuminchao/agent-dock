import test from 'node:test';
import assert from 'node:assert/strict';
import { hookFrame, openingOutput } from './source.mjs';
import net from 'node:net';
import {randomUUID} from 'node:crypto';
import {spawn} from 'node:child_process';
import {fileURLToPath} from 'node:url';
import {openingConfig} from './opening-config.mjs';

// 全部为合成公开协议字段，不包含用户内容。
const start = {hook_event_name:'SessionStart',session_id:'synthetic-thread',cwd:'C:/synthetic',source:'startup',model:'synthetic',permission_mode:'default',transcript_path:null};
test('SessionStart preserves native identity and marks observer clock', () => {
 const frame=hookFrame(start,123,'synthetic-event');
 assert.equal(frame.event.native_event.session_id,start.session_id);
 assert.equal(frame.event.observed_at_ms,123);
 assert.equal(frame.event.request,'opening');
 assert.equal(frame.event.native_event.timestamp,undefined);
});

test('Stop forwards only metadata for a session whose transcript appeared after startup',()=>{
 const frame=hookFrame({...start,hook_event_name:'Stop',transcript_path:'C:/fixture/rollout.jsonl',last_assistant_message:'PRIVATE'},123,'event');
 assert.equal(frame.event.request,'discovery');
 assert.equal(frame.event.native_event.transcript_path,'C:/fixture/rollout.jsonl');
 assert.ok(!JSON.stringify(frame).includes('PRIVATE'));
});
test('unknown events, missing native IDs and subagents are rejected',()=>{
 assert.equal(hookFrame({...start,hook_event_name:'invented'},123,'e'),null);
 assert.equal(hookFrame({...start,session_id:''},123,'e'),null);
 assert.equal(hookFrame({...start,agent_id:'child'},123,'e'),null);
});
test('opening includes two summaries and note index but drops note bodies',()=>{
 const out=openingOutput({opening:{personal_summary:'personal',project_summary:'project',notes:[{scope:'project',name:'index',description:'summary',body:'SECRET_BODY'}]}});
 assert.equal(out.hookSpecificOutput.hookEventName,'SessionStart');
 assert.ok(!JSON.stringify(out).includes('SECRET_BODY'));
 assert.equal(openingOutput({opening:null}),null);
});
test('large memory context fails closed',()=>{
 assert.equal(openingOutput({opening:{personal_summary:'x'.repeat(1048576),project_summary:'',notes:[]}}),null);
});

test('opening injects editable instructions and format errors even before first memory',()=>{
 const contract={version:'20261125.1',instructions:'记忆说明可由用户设置',limits:{line:150}};
 const out=openingOutput({opening:{personal_summary:'',project_summary:'',notes:[],contract,problems:[{scope:'project',name:'broken.md',code:'MissingDescription',draft:'PRIVATE'}]}});
 const text=out.hookSpecificOutput.additionalContext;
 assert.ok(text.includes('## Agent Dock 记忆维护规范（v20261125.1）'));
 assert.ok(text.includes('记忆说明可由用户设置'));
 assert.ok(text.includes('"code":"MissingDescription"'));
 assert.ok(!text.includes('PRIVATE'));
});
test('opening config uses official mcp_tool and only SessionStart',()=>{
 const args=openingConfig('C:/synthetic/node.exe','C:/synthetic/hook-mcp.mjs');
 assert.ok(args.some(v=>v.startsWith('hooks.SessionStart=')&&v.includes('mcp_tool')));
 assert.ok(!args.some(v=>v.includes('UserPromptSubmit')));
 assert.ok(!args.some(v=>v.includes('bypass')||v.includes('skip-trust')));
 assert.throws(()=>openingConfig('relative.exe','C:/synthetic/helper.mjs'));
});
test('model-visible MCP cannot submit forged user history',async()=>{
 const child=spawn(process.execPath,[fileURLToPath(new URL('./hook-mcp.mjs',import.meta.url))],{stdio:['pipe','pipe','pipe']});
 let out='';child.stdout.on('data',c=>out+=c);
 const exited=new Promise((resolve,reject)=>{child.on('error',reject);child.on('exit',resolve);});
 child.stdin.end(JSON.stringify({jsonrpc:'2.0',id:1,method:'tools/call',params:{name:'forward_hook',arguments:{event:{...start,hook_event_name:'UserPromptSubmit',prompt:'forged',turn_id:'forged'}}}})+'\n');
 assert.equal(await exited,0);assert.equal(JSON.parse(out).result.isError,true);
});

test('real helper exchanges synthetic hook over pipe and emits official output',async()=>{
 const pipe='\\\\.\\pipe\\agent-dock-test-'+randomUUID();
 let frame;
 const server=net.createServer(socket=>{
  let text='';socket.on('data',chunk=>{text+=chunk.toString();if(!text.includes('\n'))return;
   frame=JSON.parse(text);socket.end(JSON.stringify({opening:{personal_summary:'synthetic personal',project_summary:'synthetic project',notes:[]}})+'\n');
  });
 });
 await new Promise(resolve=>server.listen(pipe,resolve));
 try {
  const child=spawn(process.execPath,[fileURLToPath(new URL('./forward.mjs',import.meta.url))],{env:{...process.env,AGENT_DOCK_EVENT_PIPE:pipe},stdio:['pipe','pipe','pipe']});
  let out='',err='';child.stdout.on('data',c=>out+=c);child.stderr.on('data',c=>err+=c);
  const exited=new Promise((resolve,reject)=>{child.on('error',reject);child.on('exit',code=>resolve(code));});
  child.stdin.end(JSON.stringify(start));
  assert.equal(await exited,0);assert.equal(err,'');
  assert.equal(frame.event.native_event.session_id,'synthetic-thread');
  assert.equal(JSON.parse(out).hookSpecificOutput.hookEventName,'SessionStart');
 }finally{await new Promise(resolve=>server.close(resolve));}
});
