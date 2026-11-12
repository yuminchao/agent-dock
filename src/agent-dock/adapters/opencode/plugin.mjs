import {randomUUID} from 'node:crypto';
import {captureEvent,captureOpening} from './capture-core.mjs';
import {sendCaptureFrame} from './capture-transport.mjs';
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
/** 注册固定版本钩子及限时排空。Args: input 官方上下文。Returns: hooks。Raises: 无。 */
export default async function AgentDockCapture(input) {
 const state={sessionID:process.env.AGENT_DOCK_NATIVE_SESSION_ID};
 const pipe=process.env.AGENT_DOCK_EVENT_PIPE;const controller=new AbortController();let pending=0,unsent=0,closing=false;let chain=Promise.resolve();
 if(pipe&&state.sessionID)chain=chain.then(async()=>{try{
  const opening=await captureOpening(state,input.client,input.directory,controller.signal);
  if(!opening||!await send(pipe,{protocol:'agent-dock-opencode-plugin-v1',event_id:randomUUID(),event:opening},controller.signal))unsent++;
 }catch{unsent++;}});
 return {dispose:async()=>{
 closing=true;let timer;await Promise.race([chain,new Promise(resolve=>{timer=setTimeout(()=>{controller.abort();resolve();},3000);})]);clearTimeout(timer);
 await chain;if(unsent)console.error(`[AgentDockCapture] unsent=${unsent}`);return {unsent};
 },event:async({event})=>{
 if(!pipe||!['session.created','message.updated','message.part.updated','message.part.delta'].includes(event?.type))return;if(closing||pending>=64){unsent++;return;}pending++;const queuedAt=Date.now();
 chain=chain.then(async()=>{
 try{
 if(controller.signal.aborted||Date.now()-queuedAt>4000){unsent++;return;}
 if(event.type==='session.created'){
 const info=event.properties?.info;
 if(state.sessionID||!info||info.version!=='1.17.11'||info.directory!==input.directory||typeof info.id!=='string')return;
 state.sessionID=info.id;
 if(!await send(pipe,{protocol:'agent-dock-opencode-plugin-v1',event_id:randomUUID(),event:{source_version:'1.17.11',native_event:event}},controller.signal))unsent++;return;
 }
 const payload=await captureEvent(event,state,input.client,controller.signal);
 if(payload&&!await send(pipe,{protocol:'agent-dock-opencode-plugin-v1',event_id:randomUUID(),event:payload},controller.signal))unsent++;
 }catch{unsent++;}finally{pending--;}
 });await chain;
 }};
}
