import test from 'node:test';
import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import net from 'node:net';
import {randomUUID} from 'node:crypto';
import {fileURLToPath} from 'node:url';
import {mkdtemp, mkdir, cp, readFile, readdir, rm, realpath, symlink} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import path from 'node:path';

/** 运行真实MCP进程并等待全部标准输出关闭。Args: requests请求；env测试环境。Returns:退出和响应。Raises:超时。 */
async function exchange(requests,env={},entry=fileURLToPath(new URL('./hook-mcp.mjs',import.meta.url))){
 const child=spawn(process.execPath,[entry],{env:{...process.env,...env},stdio:['pipe','pipe','pipe']});
 const output=[],errors=[];child.stdout.on('data',c=>output.push(c));child.stderr.on('data',c=>errors.push(c));
 const timer=setTimeout(()=>child.kill(),12000);
 const close=new Promise((resolve,reject)=>{child.on('error',reject);child.on('close',code=>resolve(code));});
 child.stdin.end(requests.map(r=>JSON.stringify(r)).join('\n')+'\n');
 const code=await close;clearTimeout(timer);
 return {code,text:new TextDecoder('utf-8',{fatal:true}).decode(Buffer.concat(output)),errors:Buffer.concat(errors).toString('utf8')};
}

test('malformed initialize does not kill server; ping remains usable',async()=>{
 const requests=[
  {jsonrpc:'2.0',id:1,method:'initialize'},
  {jsonrpc:'2.0',id:2,method:'initialize',params:null},
  {jsonrpc:'2.0',id:3,method:'initialize',params:{protocolVersion:12}},
  {jsonrpc:'2.0',id:{forged:true},method:'ping'},
  {jsonrpc:'2.0',id:4,method:'ping',unexpected:true},
  {jsonrpc:'2.0',id:5,method:'unknown'},
  {jsonrpc:'2.0',id:6,method:'ping'}
 ];
 const result=await exchange(requests);assert.equal(result.code,0,result.errors);
 const replies=result.text.trim().split('\n').map(JSON.parse);
 assert.equal(replies.length,7);
 assert.deepEqual(replies.slice(0,3).map(r=>r.error.code),[-32602,-32602,-32602]);
 assert.equal(replies[3].id,null);assert.equal(replies[3].error.code,-32600);
 assert.equal(replies[4].error.code,-32600);assert.equal(replies[5].error.code,-32601);
 assert.deepEqual(replies[6],{jsonrpc:'2.0',id:6,result:{}});
});

test('SessionStart logs the full returned memory with a correlated outcome',async t=>{
 const root=await mkdtemp(path.join(tmpdir(),'agent-dock-hook-log-'));
 t.after(()=>rm(root,{recursive:true,force:true}));
 await cp(new URL('../',import.meta.url),path.join(root,'adapters'),{recursive:true});
 await cp(new URL('../../cli-runtime/',import.meta.url),path.join(root,'cli-runtime'),{recursive:true});
 const home=path.join(root,'private-target');
 const alias=path.join(root,'private-alias');
 await mkdir(home);
 await symlink(home,alias,process.platform==='win32'?'junction':'dir');
 const name=path.join('sessions','PRIVATE_TRANSCRIPT.jsonl');
 const pipe='\\\\.\\pipe\\agent-dock-test-'+randomUUID();
 let forwardedId, forwardedPath;
 const memory={personal_summary:'共享记忆\n第二行',project_summary:'项目摘要🙂',
  notes:[{scope:'project',name:'topic.md',description:'主题说明'}]};
 const server=net.createServer(socket=>{
  let request='';
  socket.on('data',chunk=>{
   request+=chunk.toString();
   if(!request.endsWith('\n'))return;
   const frame=JSON.parse(request);
   forwardedId=frame.event_id;
   forwardedPath=frame.event.native_event.transcript_path;
   socket.end(JSON.stringify({opening:memory})+'\n');
  });
 });
 await new Promise(resolve=>server.listen(pipe,resolve));
 try{
  const event={hook_event_name:'SessionStart',session_id:'PRIVATE_SESSION',cwd:'C:/PRIVATE_PATH',source:'startup',transcript_path:path.join(alias,name)};
  const request={jsonrpc:'2.0',id:1,method:'tools/call',params:{name:'forward_hook',arguments:{event}}};
  const entry=path.join(root,'adapters','codex','hook-mcp.mjs');
  const result=await exchange([{jsonrpc:'2.0',id:2,method:'tools/list'},request],{AGENT_DOCK_EVENT_PIPE:pipe,CODEX_HOME:alias},entry);
  assert.equal(result.code,0,result.errors);
  const reply=JSON.parse(result.text.trim().split('\n').find(line=>JSON.parse(line).id===1));
  const output=JSON.parse(reply.result.content[0].text);
  const context=output.hookSpecificOutput.additionalContext;
  assert.deepEqual(JSON.parse(context),memory);
  assert.equal(forwardedPath,path.join(await realpath(home),name));
  const directory=path.join(root,'logs');
  const logs=(await Promise.all((await readdir(directory)).map(name=>readFile(path.join(directory,name),'utf8')))).join('');
  for(const name of ['codex_session_start_received','codex_session_start_memory','codex_session_start_returned']){
   const line=logs.split('\n').find(value=>value.includes(name));
   assert.ok(line,name);
   const fields=JSON.parse(line.slice(line.indexOf('{')));
   assert.equal(fields.requestId,forwardedId);
   if(name==='codex_session_start_memory')assert.equal(fields.memoryContext,context);
  }
  assert.match(logs,/"result":"generated"/);
  assert.match(logs,/codex_hook_server_ready/);
  assert.doesNotMatch(logs,/PRIVATE_/);
  const noPipe=await exchange([request],{AGENT_DOCK_EVENT_PIPE:''},entry);
  assert.equal(JSON.parse(noPipe.text).result.content[0].text,'{}');
  const updatedLogs=(await Promise.all((await readdir(directory)).map(name=>readFile(path.join(directory,name),'utf8')))).join('');
  assert.match(updatedLogs,/codex_session_start_memory.*"result":"pipe-unavailable"/);
  assert.match(updatedLogs,/codex_session_start_returned.*"result":"no-context"/);
 }finally{await new Promise(resolve=>server.close(resolve));}
});

test('large opening and fragmented Unicode survive actual child stdout drain',async()=>{
 const pipe='\\\\.\\pipe\\agent-dock-test-'+randomUUID();
 const memory={personal_summary:'开场中文🙂'.repeat(16000),project_summary:'项目摘要',notes:[{scope:'project',name:'索引',description:'描述'}]};
 const response=Buffer.from(JSON.stringify({opening:memory})+'\n','utf8');
 const server=net.createServer(socket=>{let request='';socket.on('data',chunk=>{
  request+=chunk.toString();if(!request.includes('\n'))return;
  // 刻意在UTF-8字符内部切片，覆盖网络分片及大输出流关闭。
  socket.write(response.subarray(0,47));setImmediate(()=>{socket.write(response.subarray(47,65537));setImmediate(()=>socket.end(response.subarray(65537)));});
 });});
 await new Promise(resolve=>server.listen(pipe,resolve));
 try{
  const event={hook_event_name:'SessionStart',session_id:'synthetic',cwd:'C:/synthetic',source:'startup',transcript_path:null};
  const result=await exchange([{jsonrpc:'2.0',id:1,method:'tools/call',params:{name:'forward_hook',arguments:{event}}}],{AGENT_DOCK_EVENT_PIPE:pipe});
  assert.equal(result.code,0,result.errors);
  const reply=JSON.parse(result.text);assert.ok(!reply.result.isError);
  const output=JSON.parse(reply.result.content[0].text);
  assert.deepEqual(JSON.parse(output.hookSpecificOutput.additionalContext),memory);
 }finally{await new Promise(resolve=>server.close(resolve));}
});
