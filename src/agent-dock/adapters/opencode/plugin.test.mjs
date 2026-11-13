import {test} from 'node:test';
import assert from 'node:assert/strict';
import Plugin from './plugin.mjs';
import {captureEvent,captureOpening,mergeConfig} from './capture-core.mjs';
import {sendCaptureFrame} from './capture-transport.mjs';
import net from 'node:net';
test('正式版本、会话及单消息快照约束', async()=>{
 const info={id:'msg_a',sessionID:'ses_a',role:'user',time:{created:10}};
 const event={type:'message.updated',properties:{info}};
 assert.equal(await captureEvent(event,{sessionID:'other'},{}),null);
 const r=await captureEvent(event,{sessionID:'ses_a'},{session:{message:async()=>({data:{info,parts:[{id:'prt_a',messageID:'msg_a',sessionID:'ses_a',type:'text',text:'你好'}]}})}});
 assert.equal(r.source_version,'1.17.11'); assert.equal(r.message.parts[0].text,'你好');
 assert.equal(await captureEvent({type:'unknown',properties:{}},{sessionID:'ses_a'},{}),null);
});
test('合并原有配置保留用户字段和插件',()=>{const x=mergeConfig('{"model":"local/a","plugin":["existing"]}','file:///capture.mjs');assert.deepEqual(x,{model:'local/a',plugin:['existing','file:///capture.mjs']});});
test('插件初始化失败不影响CLI',async()=>{const p=await Plugin({});await p.event({event:{type:'unknown'}});});
test('SDK跨会话快照与parts身份拒绝',async()=>{
 const info={id:'m',sessionID:'s',role:'assistant'}; const event={type:'message.updated',properties:{info}};
 const client={session:{message:async()=>({data:{info,parts:[{id:'p',sessionID:'evil',messageID:'m'}]}})}};
 assert.equal(await captureEvent(event,{sessionID:'s'},client),null);
});
test('官方初始空消息容器等待part后再采集',async()=>{
 const info={id:'m',sessionID:'s',role:'user',time:{created:1}};
 const client={session:{message:async()=>({data:{info,parts:[]}})}};
 assert.equal(await captureEvent({type:'message.updated',properties:{info}},{sessionID:'s'},client),null);
});
import {spawnSync} from 'node:child_process';
import {mkdtempSync,writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';import path from 'node:path';
test('会话配置helper保留原路径及其他MCP，拒绝无效JSON且不回显',()=>{
 const dir=mkdtempSync(path.join(tmpdir(),'dock-config-test-'));const managed=path.join(dir,'managed.json');writeFileSync(managed,JSON.stringify({plugin:['file:///capture.mjs'],mcp:{dock:{type:'local',command:['fixture']}}}));
 const run=content=>spawnSync(process.execPath,[new URL('./prepare-config.mjs',import.meta.url).pathname.replace(/^\/(\w:)/,'$1'),managed],{encoding:'utf8',env:{...process.env,OPENCODE_CONFIG:'untouched-user-file',OPENCODE_CONFIG_CONTENT:content}});
 const good=run(JSON.stringify({model:'local/a',plugin:['other'],mcp:{other:{enabled:true}}}));assert.equal(good.status,0);const config=JSON.parse(good.stdout);assert.equal(config.model,'local/a');assert.equal(config.mcp.other.enabled,true);assert.deepEqual(config.plugin,['other','file:///capture.mjs']);
 const bad=run('private-invalid-data');assert.equal(bad.status,1);assert.equal(bad.stdout,'');assert.equal(bad.stderr.includes('private-invalid-data'),false);
});
test('JSONC配置保留URL、注释及尾逗号',()=>{const c=mergeConfig('{//comment\n"url":"https://example.test/a//b", "plugin":["old",],}', 'new');assert.equal(c.url,'https://example.test/a//b');assert.deepEqual(c.plugin,['old','new']);});
test('SDK永不resolve时dispose仍有界并取消请求',async()=>{
 const oldPipe=process.env.AGENT_DOCK_EVENT_PIPE,oldSession=process.env.AGENT_DOCK_NATIVE_SESSION_ID;
 process.env.AGENT_DOCK_EVENT_PIPE='fixture-unconnected';process.env.AGENT_DOCK_NATIVE_SESSION_ID='s';let signal;
 try{const p=await Plugin({client:{session:{message:options=>{signal=options.signal;return new Promise(()=>{});}}}});
 const eventPromise=p.event({event:{type:'message.updated',properties:{info:{sessionID:'s',id:'m'}}}});
 const start=Date.now();const summary=await p.dispose();await eventPromise;
 assert.ok(Date.now()-start<3800);assert.ok(signal.aborted);assert.ok(summary.unsent>0);
 }finally{if(oldPipe===undefined)delete process.env.AGENT_DOCK_EVENT_PIPE;else process.env.AGENT_DOCK_EVENT_PIPE=oldPipe;if(oldSession===undefined)delete process.env.AGENT_DOCK_NATIVE_SESSION_ID;else process.env.AGENT_DOCK_NATIVE_SESSION_ID=oldSession;}
});
test('积压64项dispose取消后有界返回并报告未发送',async()=>{
 const oldPipe=process.env.AGENT_DOCK_EVENT_PIPE,oldSession=process.env.AGENT_DOCK_NATIVE_SESSION_ID;
 process.env.AGENT_DOCK_EVENT_PIPE='fixture-unconnected';process.env.AGENT_DOCK_NATIVE_SESSION_ID='s';
 try{const p=await Plugin({client:{session:{message:()=>new Promise(()=>{})}}});const events=[];
 for(let i=0;i<65;i++)events.push(p.event({event:{type:'message.updated',properties:{info:{sessionID:'s',id:'m'+i}}}}));
 const start=Date.now();const result=await p.dispose();await Promise.all(events);assert.ok(Date.now()-start<3800);assert.equal(result.unsent,66);
 }finally{if(oldPipe===undefined)delete process.env.AGENT_DOCK_EVENT_PIPE;else process.env.AGENT_DOCK_EVENT_PIPE=oldPipe;if(oldSession===undefined)delete process.env.AGENT_DOCK_NATIVE_SESSION_ID;else process.env.AGENT_DOCK_NATIVE_SESSION_ID=oldSession;}
});
test('恢复只读明确session.get元数据，不读取既有消息',async()=>{
 let calls=0;const info={id:'s',version:'1.17.11',directory:'work',time:{created:1}};
 const client={session:{get:async options=>{calls++;assert.equal(options.path.id,'s');return {data:info};}}};
 assert.equal((await captureOpening({sessionID:'s'},client,'work')).native_event.type,'session.bound');
 assert.equal(await captureOpening({sessionID:'other'},client,'work').catch(()=>null),null);
 assert.equal(await captureOpening({sessionID:'s'},client,'other'),null);assert.equal(calls,3);
});
test('命名管道必须等待明确收据，拒绝未知收据及写成功假阳性',async()=>{
 const pipe=process.platform==='win32'?'\\\\.\\pipe\\dock-opencode-ack-'+process.pid:path.join(tmpdir(),'dock-opencode-ack-'+process.pid);
 let receipt={capture_outcome:'Retry'};const received=[];
 const server=net.createServer(s=>s.on('data',d=>{received.push(d.toString());s.end(JSON.stringify(receipt)+'\n');}));
 await new Promise(r=>server.listen(pipe,r));
 try{const body=Buffer.from('{"event_id":"same"}');const signal=new AbortController().signal;
 assert.equal(await sendCaptureFrame(pipe,body,signal),'Retry');receipt={capture_outcome:'Accepted'};
 assert.equal(await sendCaptureFrame(pipe,body,signal),'Accepted');assert.equal(received[0],received[1]);
 receipt={capture_outcome:'Saved'};assert.equal(await sendCaptureFrame(pipe,body,signal),'Unsent');
 receipt={capture_outcome:'Revoked'};assert.equal(await sendCaptureFrame(pipe,body,signal),'Revoked');
 }finally{await new Promise(r=>server.close(r));}
});
test('插件Busy重发完全相同frame，不重新读取SDK正文',async()=>{
 const pipe=process.platform==='win32'?'\\\\.\\pipe\\dock-opencode-retry-'+process.pid:path.join(tmpdir(),'dock-opencode-retry-'+process.pid);
 const previous={pipe:process.env.AGENT_DOCK_EVENT_PIPE,native:process.env.AGENT_DOCK_NATIVE_SESSION_ID};
 const bodies=[];let calls=0;const server=net.createServer(s=>s.on('data',d=>{bodies.push(d.toString());s.end(JSON.stringify(bodies.length===1?{source_opened:true}:{capture_outcome:bodies.length===2?'Retry':'Accepted'})+'\n');}));
 await new Promise(r=>server.listen(pipe,r));process.env.AGENT_DOCK_EVENT_PIPE=pipe;delete process.env.AGENT_DOCK_NATIVE_SESSION_ID;
 try{const info={id:'m',sessionID:'s',role:'assistant',time:{created:1}};
 const plugin=await Plugin({directory:'work',client:{session:{message:async()=>{calls++;return {data:{info,parts:[{id:'p',sessionID:'s',messageID:'m',type:'text',text:'synthetic'}]}};}}}});
 await plugin.event({event:{type:'session.created',properties:{info:{id:'s',version:'1.17.11',directory:'work'}}}});
 await plugin.event({event:{type:'message.updated',properties:{info}}});
 assert.equal((await plugin.dispose()).unsent,0);assert.equal(calls,1);assert.equal(bodies.length,3);assert.equal(bodies[1],bodies[2]);
 }finally{for(const [key,value] of [['AGENT_DOCK_EVENT_PIPE',previous.pipe],['AGENT_DOCK_NATIVE_SESSION_ID',previous.native]])if(value===undefined)delete process.env[key];else process.env[key]=value;await new Promise(r=>server.close(r));}
});
