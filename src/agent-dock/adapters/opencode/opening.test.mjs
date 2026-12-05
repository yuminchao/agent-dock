import {test} from 'node:test';
import assert from 'node:assert/strict';
import net from 'node:net';
import {tmpdir} from 'node:os';
import path from 'node:path';
import Plugin from './plugin.mjs';
import {sendCaptureResponse,sendCaptureFrame} from './capture-transport.mjs';
import {setTimeout as delay} from 'node:timers/promises';

test('opening response has a total deadline even while data keeps arriving',async()=>{
 const pipe=process.platform==='win32'?'\\\\.\\pipe\\dock-opencode-deadline-'+process.pid:path.join(tmpdir(),'dock-deadline-'+process.pid);
 const server=net.createServer(socket=>{
  socket.on('error',()=>{});
  socket.once('data',()=>{
   socket.write('{"source_opened":true');let ticks=0;
   const timer=setInterval(()=>{if(++ticks===4){clearInterval(timer);socket.end('}\n');}else socket.write(' ');},700);
   socket.once('close',()=>clearInterval(timer));
  });
 });
 await new Promise(resolve=>server.listen(pipe,resolve));
 try{
  const started=performance.now();
  assert.equal(await sendCaptureResponse(pipe,Buffer.from('{}'),new AbortController().signal),null);
  assert.ok(performance.now()-started<2600);
 }finally{await new Promise(resolve=>server.close(resolve));}
});

test('actual pipe preserves Chinese and emoji across split UTF8 code points',async()=>{
 const pipe=process.platform==='win32'?'\\\\.\\pipe\\dock-opencode-utf8-'+process.pid:path.join(tmpdir(),'dock-utf8-'+process.pid);
 const expected={source_opened:true,opening:{personal_summary:'个人记忆🙂',project_summary:'项目摘要🚀',notes:[{scope:'project',name:'主题.md',description:'中文索引🧭'}]}};
 const bytes=Buffer.from(JSON.stringify(expected)+'\n');
 const server=net.createServer(socket=>{socket.on('error',()=>{});socket.once('data',async()=>{
  let sent=0;
  for(const character of ['个','🙂']){
   const encoded=Buffer.from(character),start=bytes.indexOf(encoded);
   socket.write(bytes.subarray(sent,start+1));await delay(15);
   for(let index=1;index<encoded.length;index++){if(socket.destroyed)return;socket.write(bytes.subarray(start+index,start+index+1));await delay(15);}
   sent=start+encoded.length;
  }
  socket.end(bytes.subarray(sent));
 });});
 await new Promise(resolve=>server.listen(pipe,resolve));
 try{assert.deepEqual(await sendCaptureResponse(pipe,Buffer.from('{}'),new AbortController().signal),expected);}
 finally{await new Promise(resolve=>server.close(resolve));}
});

test('metadata requires explicit source_opened ack without claiming captured message acceptance',async()=>{
 const previous={pipe:process.env.AGENT_DOCK_EVENT_PIPE,native:process.env.AGENT_DOCK_NATIVE_SESSION_ID};
 const pipe=process.platform==='win32'?'\\\\.\\pipe\\dock-opencode-metadata-'+process.pid:path.join(tmpdir(),'dock-metadata-'+process.pid);
 let receipt={source_opened:true};const server=net.createServer(socket=>socket.on('data',()=>socket.end(JSON.stringify(receipt)+'\n')));
 await new Promise(resolve=>server.listen(pipe,resolve));process.env.AGENT_DOCK_EVENT_PIPE=pipe;
 try{
  for(const resume of [false,true])for(const ack of [true,false]){
   receipt=ack?{source_opened:true}:{capture_outcome:'Accepted'};
   if(resume)process.env.AGENT_DOCK_NATIVE_SESSION_ID='ses_exact';else delete process.env.AGENT_DOCK_NATIVE_SESSION_ID;
   const info={id:'ses_exact',version:'1.17.11',directory:'work',time:{created:1}};
   const plugin=await Plugin({directory:'work',client:{session:{get:async()=>({data:info})}}});
   if(!resume)await plugin.event({event:{type:'session.created',properties:{info}}});
   assert.equal((await plugin.dispose()).unsent,ack?0:1);
  }
  receipt={source_opened:true};assert.equal(await sendCaptureFrame(pipe,Buffer.from('{}'),new AbortController().signal),'Unsent');
 }finally{for(const [key,value] of [['AGENT_DOCK_EVENT_PIPE',previous.pipe],['AGENT_DOCK_NATIVE_SESSION_ID',previous.native]])if(value===undefined)delete process.env[key];else process.env[key]=value;await new Promise(resolve=>server.close(resolve));}
});

test('response decoder rejects malformed UTF8, caps raw bytes, and honors cancellation',async()=>{
 const pipe=process.platform==='win32'?'\\\\.\\pipe\\dock-opencode-invalid-'+process.pid:path.join(tmpdir(),'dock-invalid-'+process.pid);
 let bytes=Buffer.from([0xc3,0x0a]);
 const server=net.createServer(socket=>{socket.on('error',()=>{});socket.once('data',()=>{if(bytes)socket.end(bytes);});});
 await new Promise(resolve=>server.listen(pipe,resolve));
 try{
  assert.equal(await sendCaptureResponse(pipe,Buffer.from('{}'),new AbortController().signal),null);
  bytes=Buffer.from(JSON.stringify({opening:'中'.repeat(350000)})+'\n');assert.ok(bytes.length>1048576);
  assert.equal(await sendCaptureResponse(pipe,Buffer.from('{}'),new AbortController().signal),null);
  bytes=null;const controller=new AbortController();const pending=sendCaptureResponse(pipe,Buffer.from('{}'),controller.signal);setTimeout(()=>controller.abort(),10);assert.equal(await pending,null);
 }finally{await new Promise(resolve=>server.close(resolve));}
});

test('system hook reads exact metadata and fresh opening, whitelists index, never reads messages',async()=>{
 const previous={pipe:process.env.AGENT_DOCK_EVENT_PIPE,native:process.env.AGENT_DOCK_NATIVE_SESSION_ID};
 const pipe=process.platform==='win32'?'\\\\.\\pipe\\dock-opencode-opening-'+process.pid:path.join(tmpdir(),'dock-opening-'+process.pid);
 let enabled=true,metadataCalls=0;const frames=[];
 const server=net.createServer(socket=>{let text='';socket.on('data',data=>{text+=data;if(!text.includes('\n'))return;const frame=JSON.parse(text);frames.push(frame);socket.end(JSON.stringify({source_opened:true,opening:enabled?{personal_summary:'PERSONAL_UNIQUE 个人🙂',project_summary:'PROJECT_UNIQUE 项目🚀',notes:[{scope:'project',name:'topic.md',description:'INDEX_UNIQUE 索引🧭',body:'PRIVATE_TOPIC_BODY'}]}:null})+'\n');});});
 await new Promise(resolve=>server.listen(pipe,resolve));process.env.AGENT_DOCK_EVENT_PIPE=pipe;delete process.env.AGENT_DOCK_NATIVE_SESSION_ID;
 try{
  const info={id:'ses_exact',version:'1.17.11',directory:'work',time:{created:1}};
  const plugin=await Plugin({directory:'work',client:{session:{get:async options=>{metadataCalls++;assert.equal(options.path.id,'ses_exact');return {data:info};},message:()=>{throw Error('must not read messages');}}}});
  await plugin.event({event:{type:'session.created',properties:{info}}});
  const hook=plugin['experimental.chat.system.transform'];assert.equal(typeof hook,'function');
  const output={system:['ORIGINAL']};await hook({sessionID:'ses_exact'},output);
  assert.equal(output.system[0],'ORIGINAL');assert.equal(output.system.length,2);
  assert.ok(output.system[1].includes('PERSONAL_UNIQUE'));assert.ok(output.system[1].includes('PROJECT_UNIQUE'));assert.ok(output.system[1].includes('INDEX_UNIQUE'));assert.ok(!output.system[1].includes('PRIVATE_TOPIC_BODY'));
  const injected=JSON.parse(output.system[1]);assert.equal(injected.personal_summary,'PERSONAL_UNIQUE 个人🙂');assert.equal(injected.project_summary,'PROJECT_UNIQUE 项目🚀');assert.equal(injected.notes[0].description,'INDEX_UNIQUE 索引🧭');
  enabled=false;const off={system:['ORIGINAL']};await hook({sessionID:'ses_exact'},off);assert.deepEqual(off.system,['ORIGINAL']);
  const other={system:[]};await hook({sessionID:'other'},other);await hook({},other);assert.deepEqual(other.system,[]);assert.equal(metadataCalls,2);
  enabled=true;info.version='' ;const mismatch={system:['ORIGINAL']};await hook({sessionID:'ses_exact'},mismatch);assert.deepEqual(mismatch.system,['ORIGINAL']);
  info.version='1.17.11';info.directory='other';await hook({sessionID:'ses_exact'},mismatch);assert.deepEqual(mismatch.system,['ORIGINAL']);
  assert.equal(frames.filter(frame=>frame.event.request==='opening').length,2);assert.ok(frames.every(frame=>!frame.event.message));await plugin.dispose();
 }finally{for(const [key,value] of [['AGENT_DOCK_EVENT_PIPE',previous.pipe],['AGENT_DOCK_NATIVE_SESSION_ID',previous.native]])if(value===undefined)delete process.env[key];else process.env[key]=value;await new Promise(resolve=>server.close(resolve));}
});

test('1.19.5 official metadata uses the actual queued plugin pipe and stops after dispose',async()=>{
 const keys=['AGENT_DOCK_EVENT_PIPE','AGENT_DOCK_NATIVE_SESSION_ID','AGENT_DOCK_CLIENT_VERSION'];const previous=keys.map(key=>process.env[key]);
 const pipe=process.platform==='win32'?'\\\\.\\pipe\\dock-opencode-official-'+process.pid:path.join(tmpdir(),'dock-official-'+process.pid);
 const frames=[];const server=net.createServer(socket=>{let text='';socket.on('data',data=>{text+=data;if(!text.includes('\n'))return;frames.push(JSON.parse(text));socket.end('{"source_opened":true}\n');});});
 await new Promise(resolve=>server.listen(pipe,resolve));process.env.AGENT_DOCK_EVENT_PIPE=pipe;process.env.AGENT_DOCK_CLIENT_VERSION='1.19.5';delete process.env.AGENT_DOCK_NATIVE_SESSION_ID;
 try{
 const plugin=await Plugin({directory:'work',client:{session:{message:()=>{throw Error('no body');}}}});
 const info={id:'ses_exact',directory:'work',version:'1.19.5',title:'标题',time:{created:1}};
 const emit=event=>plugin.event({event});
 await emit({type:'session.status',properties:{sessionID:'ses_exact',status:{type:'busy'}}});assert.equal(frames.length,0);
 await emit({type:'session.created',properties:{info}});
 for(const type of ['busy','idle','retry'])await emit({type:'session.status',properties:{sessionID:'ses_exact',status:{type}}});
 await emit({type:'session.updated',properties:{info}});
 await emit({type:'session.updated',properties:{info:{...info,directory:'other'}}});
 await emit({type:'session.status',properties:{sessionID:'other',status:{type:'busy'}}});
 assert.equal(frames.length,4);assert.ok(frames.every(frame=>frame.event.source_version==='1.19.5'&&!frame.event.message));
 assert.equal((await plugin.dispose()).unsent,0);
 await emit({type:'session.status',properties:{sessionID:'ses_exact',status:{type:'busy'}}});assert.equal(frames.length,4);
 }finally{keys.forEach((key,index)=>{if(previous[index]===undefined)delete process.env[key];else process.env[key]=previous[index];});await new Promise(resolve=>server.close(resolve));}
});

test('child first and rejected receipt never poison a later main session binding',async()=>{
 const keys=['AGENT_DOCK_EVENT_PIPE','AGENT_DOCK_NATIVE_SESSION_ID','AGENT_DOCK_CLIENT_VERSION'];const previous=keys.map(key=>process.env[key]);
 const pipe=process.platform==='win32'?'\\\\.\\pipe\\dock-opencode-parent-'+process.pid:path.join(tmpdir(),'dock-parent-'+process.pid);
 const frames=[];const server=net.createServer(socket=>{let text='';socket.on('data',data=>{text+=data;if(!text.includes('\n'))return;const frame=JSON.parse(text);frames.push(frame);socket.end(JSON.stringify({source_opened:frame.event.native_event.properties.info?.id!=='ses_rejected'})+'\n');});});
 await new Promise(resolve=>server.listen(pipe,resolve));process.env.AGENT_DOCK_EVENT_PIPE=pipe;process.env.AGENT_DOCK_CLIENT_VERSION='1.19.5';delete process.env.AGENT_DOCK_NATIVE_SESSION_ID;
 try{
 const plugin=await Plugin({directory:'work',client:{session:{}}});
 const info={id:'ses_child',parentID:'ses_parent',directory:'work',version:'1.19.5',time:{created:1}};
 await plugin.event({event:{type:'session.created',properties:{info}}});assert.equal(frames.length,0);
 await plugin.event({event:{type:'session.created',properties:{info:{...info,id:'ses_rejected',parentID:null}}}});assert.equal(frames.length,1);
 await plugin.event({event:{type:'session.created',properties:{info:{...info,id:'ses_main',parentID:null}}}});
 await plugin.event({event:{type:'session.status',properties:{sessionID:'ses_main',status:{type:'busy'}}}});
 assert.equal(frames.length,3);assert.equal(frames[2].event.native_event.properties.sessionID,'ses_main');assert.equal((await plugin.dispose()).unsent,1);
 }finally{keys.forEach((key,index)=>{if(previous[index]===undefined)delete process.env[key];else process.env[key]=previous[index];});await new Promise(resolve=>server.close(resolve));}
});
