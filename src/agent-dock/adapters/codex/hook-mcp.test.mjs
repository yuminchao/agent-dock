import test from 'node:test';
import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import net from 'node:net';
import {randomUUID} from 'node:crypto';
import {fileURLToPath} from 'node:url';

/** 运行真实MCP进程并等待全部标准输出关闭。Args: requests请求；env测试环境。Returns:退出和响应。Raises:超时。 */
async function exchange(requests,env={}){
 const child=spawn(process.execPath,[fileURLToPath(new URL('./hook-mcp.mjs',import.meta.url))],{env:{...process.env,...env},stdio:['pipe','pipe','pipe']});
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
