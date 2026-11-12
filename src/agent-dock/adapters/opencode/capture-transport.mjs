import net from 'node:net';
/** 等待宿主明确收据，不将socket写成功当成已采集。
 * Args: pipe 管道；body 原始不可变字节；signal 取消。
 * Returns: Accepted/Retry/Revoked/Rejected/Unsent。Raises: 无。
 */
export function sendCaptureFrame(pipe,body,signal){
 return new Promise(resolve=>{
  if(body.length>1048576||signal.aborted){resolve('Unsent');return;}
  const socket=net.createConnection(pipe);let done=false,response='';
  const finish=outcome=>{if(done)return;done=true;signal.removeEventListener('abort',abort);socket.destroy();resolve(outcome);};
  const abort=()=>finish('Unsent');signal.addEventListener('abort',abort,{once:true});
  socket.setTimeout(2000,abort);socket.on('error',abort);socket.on('close',abort);
  socket.on('connect',()=>socket.write(Buffer.concat([body,Buffer.from('\n')])));
  socket.on('data',chunk=>{
   response+=chunk.toString('utf8');if(response.length>65536){abort();return;}
   if(!response.includes('\n'))return;
   try{const outcome=JSON.parse(response.slice(0,response.indexOf('\n'))).capture_outcome;
    finish(['Accepted','Retry','Revoked','Rejected'].includes(outcome)?outcome:'Unsent');
   }catch{abort();}
  });
 });
}
