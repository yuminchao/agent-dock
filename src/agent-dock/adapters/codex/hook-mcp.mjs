// 固定版本正式 mcp_tool hook，避开 Windows shell 的标准输入转发。
import {spawn} from 'node:child_process';
import {fileURLToPath} from 'node:url';
import {rejectDuplicateKeys} from './strict-json.mjs';
import {randomUUID} from 'node:crypto';
import {logger} from '../../cli-runtime/common/logging.mjs';
let buffer=Buffer.alloc(0),queue=Promise.resolve(),pending=0;
const reply=(id,result)=>process.stdout.write(JSON.stringify({jsonrpc:'2.0',id,result})+'\n');
const error=(id,code,message)=>process.stdout.write(JSON.stringify({jsonrpc:'2.0',id,error:{code,message}})+'\n');
const object=value=>value!==null&&typeof value==='object'&&!Array.isArray(value);
const validId=value=>typeof value==='string'||(typeof value==='number'&&Number.isSafeInteger(value));
/** 按官方钩子输入调用有界桥接器。Args: event 官方事件。Returns: hook JSON文本。Raises: 超时或执行错误。 */
async function forward(event,requestId){
 return await new Promise((resolve,reject)=>{
  const argv=[fileURLToPath(new URL('./forward.mjs',import.meta.url))];
  if(requestId)argv.push(requestId);
  const child=spawn(process.execPath,argv,{windowsHide:true,env:process.env,stdio:['pipe','pipe','ignore']});
  const chunks=[];let size=0,settled=false;
  const fail=reason=>{if(settled)return;settled=true;clearTimeout(timer);child.kill();reject(reason);};
  const timer=setTimeout(()=>fail(Error('HookDeadline')),7300);
  child.stdout.on('data',chunk=>{size+=chunk.length;if(size>1048576){fail(Error('HookOutputLimit'));return;}chunks.push(chunk);});
  child.on('error',fail);
  child.stdout.on('error',fail);
  child.on('close',code=>{
   if(settled)return;
   settled=true;clearTimeout(timer);
   if(code!==0){reject(Error('HookProcessFailed'));return;}
   try{resolve(new TextDecoder('utf-8',{fatal:true}).decode(Buffer.concat(chunks)));}catch{reject(Error('HookOutputEncoding'));}
  });
  child.stdin.on('error',()=>{});child.stdin.end(JSON.stringify(event));
 });
}
/** 处理唯一顺序的 MCP 请求。Args: line 严格JSON。Returns: 无。Raises: 错误按MCP响应处理。 */
async function handle(line){
 let request;try{const text=new TextDecoder('utf-8',{fatal:true}).decode(line);request=JSON.parse(text);rejectDuplicateKeys(text);}catch{return error(null,-32700,'Parse error');}
 if(!object(request)||request.jsonrpc!=='2.0'||typeof request.method!=='string'||!request.method||
  Object.keys(request).some(key=>!['jsonrpc','id','method','params'].includes(key))||
  (Object.hasOwn(request,'id')&&!validId(request.id)))return error(null,-32600,'Invalid Request');
 if(!Object.hasOwn(request,'id'))return; // MCP 通知不产生响应。
 if(Object.hasOwn(request,'params')&&!object(request.params))return error(request.id,-32602,'Invalid params');
 if(request.method==='initialize'){
  const params=request.params;
  if(!object(params)||typeof params.protocolVersion!=='string'||!params.protocolVersion||params.protocolVersion.length>64||
   !object(params.capabilities)||!object(params.clientInfo)||typeof params.clientInfo.name!=='string'||typeof params.clientInfo.version!=='string'||
   Object.keys(params).some(key=>!['protocolVersion','capabilities','clientInfo','_meta'].includes(key)))return error(request.id,-32602,'Invalid params');
  return reply(request.id,{protocolVersion:params.protocolVersion,capabilities:{tools:{}},serverInfo:{name:'agent-dock-codex-hook',version:'0.157.1'}});
 }
 if(request.method==='ping')return reply(request.id,{});
 if(request.method==='tools/list'){
  logger.debug('codex_hook_server_ready');
  return reply(request.id,{tools:[{name:'forward_hook',description:'Forward Codex lifecycle hook to its native session host',inputSchema:{type:'object',properties:{event:{type:'object'}},required:['event'],additionalProperties:false}}]});
 }
 if(request.method==='tools/call'){
  if(!object(request.params)||request.params.name!=='forward_hook'||!object(request.params.arguments)||
   Object.keys(request.params).some(key=>!['name','arguments','_meta'].includes(key))||
   Object.keys(request.params.arguments).some(key=>key!=='event')||!object(request.params.arguments.event))return error(request.id,-32602,'Invalid params');
  // 普通模型可调用 MCP 工具，因此只允许开场只读请求；绝不接受用户/助手消息注入。
  if(!['SessionStart','Stop'].includes(request.params.arguments.event.hook_event_name))return reply(request.id,{isError:true,content:[{type:'text',text:'Only read-only session metadata is supported'}]});
  const event=request.params.arguments.event;
  const requestId=event.hook_event_name==='SessionStart'?randomUUID():undefined;
  const started=Date.now();
  if(requestId)logger.debug('codex_session_start_received',{requestId});
  try{
   const output=await forward(event,requestId);
   if(requestId)logger.debug('codex_session_start_returned',{requestId,result:output?'returned':'no-context',durationMs:Date.now()-started});
   return reply(request.id,{content:[{type:'text',text:output||'{}'}]});
  }catch(error){
   if(requestId)logger.warn('codex_session_start_returned',{requestId,result:error.message==='HookDeadline'?'timeout':'unavailable',durationMs:Date.now()-started});
   return reply(request.id,{isError:true,content:[{type:'text',text:'Hook unavailable'}]});
  }
 }
 error(request.id,-32601,'Method not found');
}
process.stdin.on('data',chunk=>{
 buffer=Buffer.concat([buffer,chunk]);if(buffer.length>1048576)process.exit(1);
 let end;while((end=buffer.indexOf(10))>=0){if(++pending>32)process.exit(1);const line=buffer.subarray(0,end);buffer=buffer.subarray(end+1);queue=queue.then(()=>handle(line)).catch(()=>error(null,-32603,'Internal error')).finally(()=>pending--);}
});
// 自然退出等待stdout排空；process.exit会截断已经排队的大响应。
process.stdin.on('end',()=>{queue.then(()=>{process.exitCode=0;},()=>{process.exitCode=1;});});
