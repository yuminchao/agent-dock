import net from 'node:net';
import {randomUUID} from 'node:crypto';
import {hookFrame,openingOutput} from './source.mjs';
import {rejectDuplicateKeys} from './strict-json.mjs';
import {logger} from '../../cli-runtime/common/logging.mjs';
import path from 'node:path';
import {realpath} from 'node:fs/promises';
import {codexHome} from '../../cli-runtime/clients/codex-catalog.mjs';

const requestId=process.argv[2];
const started=Date.now();
const memoryResult=(level,result,fields={})=>{
 if(requestId)logger[level]('codex_session_start_memory',{requestId,result,durationMs:Date.now()-started,...fields});
};
const pipe=process.env.AGENT_DOCK_EVENT_PIPE;
if (!pipe || !/^\\\\\.\\pipe\\agent-dock-[a-zA-Z0-9-]+$/.test(pipe)) {
 memoryResult('warn','pipe-unavailable');
 process.exit(0);
}
const limit=1048576;
let chunks=[],size=0,done=false;
const overall=setTimeout(()=>process.exit(0),7500);
process.stdin.on('data',chunk=>{size+=chunk.length;if(size>limit)process.exit(0);chunks.push(chunk);});
process.stdin.on('error',()=>process.exit(0));
process.stdin.on('end',async ()=>{
 let frame;
 try {
  const input=new TextDecoder('utf-8',{fatal:true}).decode(Buffer.concat(chunks));
  const event=JSON.parse(input);rejectDuplicateKeys(input);
  frame=hookFrame(event,Date.now(),requestId??randomUUID());
 } catch {memoryResult('warn','invalid');clearTimeout(overall);return;}
 chunks=[];
 if (!frame) {memoryResult('warn','invalid');clearTimeout(overall);return;}
 const event=frame.event.native_event;
 if(typeof event.transcript_path==='string' && path.isAbsolute(event.transcript_path)){
  const home=codexHome(process.env);
  const relative=path.relative(home,event.transcript_path);
  // 只解析配置入口，转录目录和文件仍由宿主逐层核验。
  if(relative.startsWith('sessions'+path.sep)){
   try{event.transcript_path=path.join(await realpath(home),relative);}
   catch{/* 文件暂不可用时保留原路径，交给宿主处理。 */}
  }
 }
 const opening=frame.event.request==='opening';
 const bytes=Buffer.from(JSON.stringify(frame)+'\n');
 if(bytes.length>limit){memoryResult('warn','invalid');clearTimeout(overall);return;}
 const deadline=Date.now()+(opening?6500:1000);
 /** 有界重试等待宿主登记真实根进程。Args: 无。Returns: 无。Raises: 错误静默关闭。 */
 const connect=()=>{
  if(done||Date.now()>=deadline){if(!done)memoryResult('warn','timeout');clearTimeout(overall);return;}
  const socket=net.createConnection(pipe);let received=[],count=0;
  const timer=setTimeout(()=>{done=true;memoryResult('warn','timeout');socket.destroy();clearTimeout(overall);},Math.max(1,deadline-Date.now()));
  socket.on('connect',()=>socket.write(bytes));
  socket.on('error',()=>{
   clearTimeout(timer);
   if(!done&&opening&&Date.now()+50<deadline)setTimeout(connect,50);
   else {if(!done)memoryResult('warn','pipe-unavailable');clearTimeout(overall);}
  });
  socket.on('close',()=>clearTimeout(timer));
  socket.on('data',chunk=>{
   count+=chunk.length;if(count>limit){done=true;memoryResult('warn','invalid');socket.destroy();clearTimeout(overall);return;}
   received.push(chunk);const buffer=Buffer.concat(received);const end=buffer.indexOf(10);if(end<0)return;
   done=true;clearTimeout(overall);socket.destroy();
   if(opening)try{
    const text=new TextDecoder('utf-8',{fatal:true}).decode(buffer.subarray(0,end));
    const response=JSON.parse(text);rejectDuplicateKeys(text);const out=openingOutput(response);
    if(out){
     const memory=response.opening;
     const memoryContext=out.hookSpecificOutput.additionalContext;
     memoryResult('debug','generated',{
      memoryContext,contextBytes:Buffer.byteLength(memoryContext),noteCount:memory.notes.length,
      hasPersonalSummary:!!memory.personal_summary,hasProjectSummary:!!memory.project_summary,
     });
     process.stdout.write(JSON.stringify(out));
    }else if(typeof response?.capture_error==='string')memoryResult('warn','rejected');
    else if(response?.opening==null)memoryResult('warn','unavailable');
    else {
     const memory=response.opening;
     const empty=memory?.personal_summary===''&&memory.project_summary===''&&Array.isArray(memory.notes)&&memory.notes.length===0&&!memory.contract?.instructions&&!memory.problems?.length;
     memoryResult(empty?'debug':'warn',empty?'empty':'invalid');
    }
   }catch{memoryResult('warn','invalid');}
  });
 };
 connect();
});
