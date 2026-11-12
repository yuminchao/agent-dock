import net from 'node:net';

export const name = 'agent-dock-dsh-source';
export const inject = ['sessions','systemPrompt'];
const LIMIT = 1024 * 1024;
const REVISION = '5329bef04d71e003ce07dd978d84dc2c4ab0795b';

/** 封装官方原始事件，不推断正文角色或重放旧会话。
 * Args: session 官方会话；event 官方追加事件。
 * Returns: 具有稳定身份的无损帧，或 null。
 * Raises: 无。
 */
export function eventFrame(session, event) {
 if (typeof session.id !== 'string' || !Number.isSafeInteger(event.seq) || event.seq < 0) return null;
 return {protocol:'agent-dock-dsh-plugin-v1',event_id:`dsh:${session.id}:${event.seq}`,event:{source_version:'0.0.1',source_revision:REVISION,session:{id:session.id,parentSession:session.header.parentSession,origin:session.header.origin,seedLength:session.header.seedLength},native_event:event}};
}

/** 通过公共管道执行有界请求；连接与计时器均不阻止 CLI 退出。
 * Args: endpoint 管道；frame JSON 帧；reply 是否读取响应；signal 可选取消信号。
 * Returns: 响应对象或 null。
 * Raises: 无，网络错误在本边界吸收。
 */
export function request(endpoint, frame, reply=false, signal) {
 return new Promise(resolve=>{
  if(signal?.aborted||typeof endpoint!=='string'||!endpoint.startsWith('\\\\.\\pipe\\')) {resolve(null);return;}
  const body=Buffer.from(JSON.stringify(frame)+'\n');if(body.length>LIMIT){resolve(null);return;}
  let buffer=Buffer.alloc(0),done=false;
  const socket=net.createConnection(endpoint);socket.unref();
  const finish=value=>{if(done)return;done=true;clearTimeout(timer);signal?.removeEventListener('abort',abort);socket.destroy();resolve(value);};
  const abort=()=>finish(null);
  const timer=setTimeout(()=>finish(null),1500);timer.unref();
  signal?.addEventListener('abort',abort,{once:true});
  socket.on('error',()=>finish(null));socket.on('end',()=>finish(null));
  socket.on('connect',()=>{if(done||signal?.aborted)return;socket.write(body,()=>{if(!reply)finish(true);});});
  socket.on('data',chunk=>{if(buffer.length+chunk.length>LIMIT){finish(null);return;}buffer=Buffer.concat([buffer,chunk]);const end=buffer.indexOf(10);if(end>=0){try{finish(JSON.parse(new TextDecoder('utf-8',{fatal:true}).decode(buffer.subarray(0,end))));}catch{finish(null);}}});
 });
}

/** 在官方 Cordis 上注册非阻塞采集与可选开场摘要。
 * Args: ctx Cordis 上下文；config 工作台公共端点及开关。
 * Returns: 无。仅订阅注册之后的 session/event，不枚举持久化日志。
 * Raises: 无；失效端点不影响模型调用。
 */
export function apply(ctx, config={}) {
 const endpoint=config.endpoint??process.env.AGENT_DOCK_EVENT_PIPE;
 let disposed=false,closing=false,bytes=0,chain=Promise.resolve();
 const announced=new Set();
 const pendingOpenings=new Set();
 const remove=ctx.on('session/event',(session,event)=>{
  if(disposed||closing)return;
  try{
   announce(session);
   // 分片和待执行调用没有完整消息身份；正式 assembled message 保留内容块和调用 ID。
   if(event.type==='assistant/chunk'||event.type==='tool/call')return;
   const frame=eventFrame(session,event);if(!frame)return;
   const frozen=JSON.parse(JSON.stringify(frame));
   const size=Buffer.byteLength(JSON.stringify(frozen));if(bytes+size>LIMIT)return;
   bytes+=size;chain=chain.then(async()=>{
    const deadline=Date.now()+5000;
    while(!disposed&&Date.now()<deadline){
     const reply=await request(endpoint,frozen,true);
     if(reply&&reply.capture_outcome!=='Retry')return reply;
     if(disposed)return null;
     await new Promise(resolve=>{const timer=setTimeout(resolve,25);timer.unref();});
    }
    return null;
   }).catch(()=>null).finally(()=>{bytes-=size;});
  }catch{}
 });
 let memoryText='';
 let openingReady=Promise.resolve();
 const removeAssembly=ctx.on('system-prompt/assemble',async (assembly,_context,next)=>{await openingReady;if(!disposed&&memoryText)assembly.sections.push({name:'agent-dock-memory',text:memoryText});return next();});
 function announce(session){
  if(disposed||closing||announced.has(session.id))return;announced.add(session.id);
  const frame={protocol:'agent-dock-dsh-plugin-v1',event_id:`dsh:${session.id}:opening`,event:{source_version:'0.0.1',source_revision:REVISION,session:session.header,request:'opening',cwd:session.header.cwd??process.cwd()}};
  const size=Buffer.byteLength(JSON.stringify(frame));
  if(bytes+size>LIMIT)return;
  bytes+=size;
  const controller=new AbortController();pendingOpenings.add(controller);
  const deadline=Date.now()+1500;
  let timer;
  const expired=new Promise(resolve=>{
   controller.signal.addEventListener('abort',()=>resolve(null),{once:true});
   timer=setTimeout(()=>controller.abort(),1500);timer.unref();
  });
  // 摘要由接收器按认证连接的项目身份决定，插件不能指定 root/workspace。
  const queued=chain.then(()=>disposed||controller.signal.aborted||Date.now()>=deadline?null:request(endpoint,frame,true,controller.signal));
  openingReady=Promise.race([queued,expired]).then(reply=>{
   if(!disposed&&!controller.signal.aborted&&Date.now()<deadline&&config.opening===true&&ctx.systemPrompt&&reply?.opening){
    const opening=reply.opening;
    const text=[opening.personal_summary,opening.project_summary,JSON.stringify(opening.notes)].filter(x=>typeof x==='string').join('\n\n');
    if(Buffer.byteLength(text)<LIMIT)memoryText=text;
   }
  }).catch(()=>{}).finally(()=>{clearTimeout(timer);controller.abort();pendingOpenings.delete(controller);bytes-=size;});
  chain=openingReady;
 }
 const removeCreated=ctx.on('session/created',announce);
 ctx.on('dispose',()=>{
  closing=true;for(const controller of pendingOpenings)controller.abort();remove();removeCreated();removeAssembly();memoryText='';
  // 官方退出等待 fiber.dispose；最多保活 1500ms 排空既有完整消息队列。
  let timer;
  return Promise.race([chain,new Promise(resolve=>{timer=setTimeout(resolve,1500);})]).finally(()=>{clearTimeout(timer);disposed=true;});
 });
}
export default {name,inject,apply};
