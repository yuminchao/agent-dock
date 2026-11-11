import net from 'node:net';
import {randomUUID} from 'node:crypto';
import {hookFrame,openingOutput} from './source.mjs';
import {rejectDuplicateKeys} from './strict-json.mjs';

const pipe=process.env.AGENT_DOCK_EVENT_PIPE;
if (!pipe || !/^\\\\\.\\pipe\\agent-dock-[a-zA-Z0-9-]+$/.test(pipe)) process.exit(0);
const limit=1048576;
let chunks=[],size=0,done=false;
const overall=setTimeout(()=>process.exit(0),7500);
process.stdin.on('data',chunk=>{size+=chunk.length;if(size>limit)process.exit(0);chunks.push(chunk);});
process.stdin.on('error',()=>process.exit(0));
process.stdin.on('end',()=>{
 let frame;
 try {
  const input=new TextDecoder('utf-8',{fatal:true}).decode(Buffer.concat(chunks));
  const event=JSON.parse(input);rejectDuplicateKeys(input);
  frame=hookFrame(event,Date.now(),randomUUID());
 } catch {clearTimeout(overall);return;}
 chunks=[];
 if (!frame) {clearTimeout(overall);return;}
 const opening=frame.event.request==='opening';
 const bytes=Buffer.from(JSON.stringify(frame)+'\n');
 if(bytes.length>limit){clearTimeout(overall);return;}
 const deadline=Date.now()+(opening?6500:1000);
 /** 有界重试等待宿主登记真实根进程。Args: 无。Returns: 无。Raises: 错误静默关闭。 */
 const connect=()=>{
  if(done||Date.now()>=deadline){clearTimeout(overall);return;}
  const socket=net.createConnection(pipe);let received=[],count=0;
  const timer=setTimeout(()=>{done=true;socket.destroy();clearTimeout(overall);},Math.max(1,deadline-Date.now()));
  socket.on('connect',()=>socket.write(bytes));
  socket.on('error',()=>{clearTimeout(timer);if(!done&&opening&&Date.now()+50<deadline)setTimeout(connect,50);else clearTimeout(overall);});
  socket.on('close',()=>clearTimeout(timer));
  socket.on('data',chunk=>{
   count+=chunk.length;if(count>limit){done=true;socket.destroy();clearTimeout(overall);return;}
   received.push(chunk);const buffer=Buffer.concat(received);const end=buffer.indexOf(10);if(end<0)return;
   done=true;clearTimeout(overall);socket.destroy();
   if(opening)try{
    const text=new TextDecoder('utf-8',{fatal:true}).decode(buffer.subarray(0,end));
    const response=JSON.parse(text);rejectDuplicateKeys(text);const out=openingOutput(response);
    if(out)process.stdout.write(JSON.stringify(out));
   }catch{}
  });
 };
 connect();
});
