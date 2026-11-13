import {randomUUID} from 'node:crypto';
import {captureEvent,captureOpening} from './capture-core.mjs';
import {sendCaptureFrame,sendCaptureResponse} from './capture-transport.mjs';
/** 有界、限时命名管道发送，无正文日志。Args: pipe 端点；frame 帧；signal 取消。Returns: 成功状态。Raises: 不向CLI传播。 */
async function send(pipe,frame,signal) {
 const body=Buffer.from(JSON.stringify(frame));const deadline=Date.now()+4000;
 while(!signal.aborted){
  const outcome=await sendCaptureFrame(pipe,body,signal);
  if(outcome==='Accepted')return true;
  if(outcome!=='Retry'||Date.now()>=deadline)return false;
  await new Promise(resolve=>setTimeout(resolve,25));
 }return false;
}
/** 仅元数据绑定使用明确 source_opened 收据，不代表消息已被采集。
 * Args: pipe: 宿主管道；frame: 元数据帧；signal: 取消信号。
 * Returns: 宿主是否明确绑定来源。Raises: 不向 CLI 传播。
 */
async function sendMetadata(pipe,frame,signal) {
 const response=await sendCaptureResponse(pipe,Buffer.from(JSON.stringify(frame)),signal);
 return response?.source_opened===true&&!response.capture_error&&!['Rejected','Revoked'].includes(response.capture_outcome);
}
/** 注册固定版本钩子及限时排空。Args: input 官方上下文。Returns: hooks。Raises: 无。 */
export default async function AgentDockCapture(input) {
 const state={sessionID:process.env.AGENT_DOCK_NATIVE_SESSION_ID};
 const pipe=process.env.AGENT_DOCK_EVENT_PIPE;const controller=new AbortController();let pending=0,unsent=0,closing=false;let chain=Promise.resolve();
 if(pipe&&state.sessionID)chain=chain.then(async()=>{try{
  const opening=await captureOpening(state,input.client,input.directory,controller.signal);
  if(!opening||!await sendMetadata(pipe,{protocol:'agent-dock-opencode-plugin-v1',event_id:randomUUID(),event:opening},controller.signal))unsent++;
 }catch{unsent++;}});
 return {dispose:async()=>{
 closing=true;let timer;await Promise.race([chain,new Promise(resolve=>{timer=setTimeout(()=>{controller.abort();resolve();},3000);})]);clearTimeout(timer);
 await chain;if(unsent)console.error(`[AgentDockCapture] unsent=${unsent}`);return {unsent};
 },'experimental.chat.system.transform':async(hook,output)=>{
 // 每次正式模型请求重新读取当前开关，不缓存摘要；只接受已绑定的精确会话。
 // Args: hook: 官方 sessionID；output: 官方 system 数组。Returns: 原地追加摘要。Raises: 不向 CLI 传播。
 try{
  await chain;
  if(closing||!pipe||!state.sessionID||hook.sessionID!==state.sessionID||!Array.isArray(output.system))return;
  const opening=await captureOpening(state,input.client,input.directory,controller.signal);if(!opening)return;
  const response=await sendCaptureResponse(pipe,Buffer.from(JSON.stringify({protocol:'agent-dock-opencode-plugin-v1',event_id:randomUUID(),event:opening})),controller.signal);
  if(closing||controller.signal.aborted)return;
  const value=response?.source_opened===true&&!response.capture_error?response.opening:null;
  if(!value||typeof value.personal_summary!=='string'||typeof value.project_summary!=='string'||!Array.isArray(value.notes)||value.notes.length>1000)return;
  const notes=[];for(const note of value.notes){if(!note||!['scope','name','description'].every(key=>typeof note[key]==='string'))return;notes.push({scope:note.scope,name:note.name,description:note.description});}
  const text=JSON.stringify({personal_summary:value.personal_summary,project_summary:value.project_summary,notes});
  if(Buffer.byteLength(text)<=262144&&(value.personal_summary||value.project_summary||notes.length))output.system.push(text);
 }catch{}
 },event:async({event})=>{
 if(!pipe||!['session.created','message.updated','message.part.updated','message.part.delta'].includes(event?.type))return;if(closing||pending>=64){unsent++;return;}pending++;const queuedAt=Date.now();
 chain=chain.then(async()=>{
 try{
 if(controller.signal.aborted||Date.now()-queuedAt>4000){unsent++;return;}
 if(event.type==='session.created'){
 const info=event.properties?.info;
 if(state.sessionID||!info||info.version!=='1.17.11'||info.directory!==input.directory||typeof info.id!=='string')return;
 state.sessionID=info.id;
 if(!await sendMetadata(pipe,{protocol:'agent-dock-opencode-plugin-v1',event_id:randomUUID(),event:{source_version:'1.17.11',native_event:event}},controller.signal))unsent++;return;
 }
 const payload=await captureEvent(event,state,input.client,controller.signal);
 if(payload&&!await send(pipe,{protocol:'agent-dock-opencode-plugin-v1',event_id:randomUUID(),event:payload},controller.signal))unsent++;
 }catch{unsent++;}finally{pending--;}
 });await chain;
 }};
}
