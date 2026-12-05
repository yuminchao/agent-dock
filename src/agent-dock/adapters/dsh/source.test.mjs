import {test} from 'node:test';
import assert from 'node:assert/strict';
import {eventFrame, apply, request} from './source-plugin.mjs';
import net from 'node:net';
import {setTimeout as delay} from 'node:timers/promises';

async function pipeServer(handler){
 const endpoint=`\\\\.\\pipe\\dsh-source-regression-${process.pid}-${Math.random()}`;
 const sockets=new Set();const server=net.createServer(socket=>{sockets.add(socket);socket.on('error',()=>{});socket.on('close',()=>sockets.delete(socket));handler(socket);});
 await new Promise(resolve=>server.listen(endpoint,resolve));
 return {endpoint,close:()=>{for(const socket of sockets)socket.destroy();return new Promise(resolve=>server.close(resolve));}};
}
test('split Chinese UTF-8 reply is exact and malformed UTF-8 rejected',async()=>{
 for(const invalid of [false,true]){
  const expected={opening:{personal_summary:'个人记忆：中文',project_summary:'项目',notes:[]}};
  const body=invalid?Buffer.from([123,34,120,34,58,34,255,34,125,10]):Buffer.from(JSON.stringify(expected)+'\n');
  const split=invalid?7:body.indexOf(Buffer.from('个'))+1;
  const pipe=await pipeServer(socket=>socket.once('data',async()=>{socket.write(body.subarray(0,split));await delay(30);socket.write(body.subarray(split));}));
  try{assert.deepEqual(await request(pipe.endpoint,{},true),invalid?null:expected);}finally{await pipe.close();}
 }
});
test('opening deadline includes queued sessions and dispose prevents delayed sends',async()=>{
 const frames=[];const pipe=await pipeServer(socket=>socket.once('data',data=>{frames.push(JSON.parse(data));}));
 try{
  const hooks=new Map();const ctx={on(name,fn){hooks.set(name,fn);return()=>{};},systemPrompt:{}};
  apply(ctx,{endpoint:pipe.endpoint,opening:true});
  const start=Date.now();
  for(let n=0;n<3;n++)hooks.get('session/created')({id:`s${n}`,header:{id:`s${n}`,createdAt:Date.now()}});
  const assembly={sections:[]};await hooks.get('system-prompt/assemble')(assembly,{},()=>assembly);
  assert.ok(Date.now()-start<1900,'all sessions share a trigger-relative deadline');
  assert.ok(frames.every(frame=>frame.event.session.id==='s0'),'expired queued openings never reach the server');
  hooks.get('session/created')({id:'cancelled',header:{id:'cancelled'}});
  hooks.get('dispose')();
  const count=frames.length;await delay(1700);assert.equal(frames.length,count,'disposed opening cannot send later');
  assert.deepEqual(assembly.sections,[]);
 }finally{await pipe.close();}
});

test('official event identity and typed blocks remain lossless',()=>{
 const session={id:'native',header:{parentSession:'parent'}};
 const event={type:'user/message',seq:42,time:12,data:{id:'msg',role:'user',source:{kind:'inject'},content:[{type:'text',text:'quoted'}]}};
 const frame=eventFrame(session,event);
 assert.equal(frame.event_id,'dsh:native:42');assert.deepEqual(frame.event.native_event,event);
 assert.equal(frame.event.session.parentSession,'parent');
 assert.equal(eventFrame(session,{...event,seq:-1}),null);
});

test('opening carries editable instructions and clears previous memory when disabled',async()=>{
 let enabled=true;
 const pipe=await pipeServer(socket=>socket.once('data',()=>socket.end(JSON.stringify({opening:enabled?{personal_summary:'',project_summary:'',notes:[],contract:{version:'20261125.1',instructions:'自定义说明',limits:{}},problems:[{scope:'project',name:'bad.md',code:'MissingDescription'}]}:null})+'\n')));
 const hooks=new Map();const ctx={on(name,fn){hooks.set(name,fn);return()=>{};},systemPrompt:{}};
 try{
  apply(ctx,{endpoint:pipe.endpoint,opening:true});
  hooks.get('session/created')({id:'one',header:{id:'one'}});
  const first={sections:[]};await hooks.get('system-prompt/assemble')(first,{},()=>first);
  assert.equal(JSON.parse(first.sections[0].text).contract.instructions,'自定义说明');
  enabled=false;hooks.get('session/created')({id:'two',header:{id:'two'}});
  const second={sections:[]};await hooks.get('system-prompt/assemble')(second,{},()=>second);
  assert.deepEqual(second.sections,[]);
 }finally{await hooks.get('dispose')();await pipe.close();}
});
test('registration never enumerates seed history and dispose removes listeners',()=>{
 const hooks=new Map();let removed=0;
 const ctx={on(name,fn){hooks.set(name,fn);return()=>{removed++;};},systemPrompt:{section(){throw Error('off must not inject');}}};
 apply(ctx,{});assert.ok(hooks.has('session/event'));hooks.get('dispose')();assert.equal(removed,3);
});

test('Retry reuses immutable original frame and terminal acknowledgement stops resending',async()=>{
 const bodies=[];let finish;const done=new Promise(resolve=>{finish=resolve;});
 const pipe=await pipeServer(socket=>socket.once('data',data=>{
  const frame=JSON.parse(data);
  if(frame.event.request==='opening'){socket.end('{}\n');return;}
  bodies.push(data.toString());socket.end(JSON.stringify({capture_outcome:bodies.length===1?'Retry':'Accepted'})+'\n');
  if(bodies.length===2)finish();
 }));
 const hooks=new Map();const ctx={on(name,fn){hooks.set(name,fn);return()=>{};},systemPrompt:{}};
 try{
  apply(ctx,{endpoint:pipe.endpoint});
  const event={type:'user/message',seq:1,time:2,data:{id:'native',role:'user',source:{kind:'user'},content:[{type:'text',text:'original'}]}};
  hooks.get('session/event')({id:'session',header:{id:'session',createdAt:1}},event);
  event.data.content[0].text='mutated after trigger';
  await Promise.race([done,delay(2000).then(()=>{throw Error('missing retry acknowledgement');})]);
  await delay(75);assert.equal(bodies.length,2);assert.equal(bodies[0],bodies[1]);assert.equal(JSON.parse(bodies[0]).event.native_event.data.content[0].text,'original');
 }finally{hooks.get('dispose')();await pipe.close();}
});

test('dispose drains queued final assembled messages with a bounded deadline',async()=>{
 const delivered=[];const pipe=await pipeServer(socket=>socket.once('data',async data=>{
  const frame=JSON.parse(data);await delay(40);
  if(frame.event.native_event)delivered.push(frame.event.native_event.type);
  socket.end('{"capture_outcome":"Accepted"}\n');
 }));
 const hooks=new Map();const ctx={on(name,fn){hooks.set(name,fn);return()=>{};},systemPrompt:{}};
 try{
  apply(ctx,{endpoint:pipe.endpoint});
  const session={id:'session',header:{id:'session',createdAt:1}};
  hooks.get('session/created')(session);
  hooks.get('session/event')(session,{type:'assistant/message',seq:1,time:2,data:{message:{id:'native',role:'assistant',source:{kind:'model'},content:[{type:'text',text:'final'}]}}});
  const start=Date.now();await hooks.get('dispose')();
  assert.ok(Date.now()-start<1800);assert.deepEqual(delivered,['assistant/message']);
 }finally{await pipe.close();}
});

test('dispose drains a real-service-latency stream queue before final assembled message',async()=>{
 const delivered=[];const pipe=await pipeServer(socket=>socket.once('data',async data=>{
  const frame=JSON.parse(data);await delay(25);if(frame.event.native_event)delivered.push(frame.event.native_event);
  socket.end('{"capture_outcome":"Accepted"}\n');
 }));
 const hooks=new Map();const ctx={on(name,fn){hooks.set(name,fn);return()=>{};},systemPrompt:{}};
 try{
  apply(ctx,{endpoint:pipe.endpoint});const session={id:'session',header:{id:'session',createdAt:1}};
  for(let seq=0;seq<80;seq++)hooks.get('session/event')(session,{type:'assistant/chunk',seq,time:seq,data:{}});
  hooks.get('session/event')(session,{type:'assistant/message',seq:80,time:80,data:{message:{id:'final-native',role:'assistant',source:{kind:'model'},content:[{type:'text',text:'final'}]}}});
  const start=Date.now();await hooks.get('dispose')();assert.ok(Date.now()-start<5500);
  assert.equal(delivered.length,1);assert.equal(delivered.at(-1).data.message.id,'final-native');
  assert.ok(delivered.every(event=>event.type!=='assistant/chunk'&&event.type!=='tool/call'));
 }finally{await pipe.close();}
});
