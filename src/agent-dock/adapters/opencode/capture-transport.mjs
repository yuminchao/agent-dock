import net from 'node:net';
/** 等待宿主明确收据，不将socket写成功当成已采集。
 * Args: pipe 管道；body 原始不可变字节；signal 取消。
 * Returns: Accepted/Retry/Revoked/Rejected/Unsent。Raises: 无。
 */
export function sendCaptureFrame(pipe,body,signal){
 return sendCaptureResponse(pipe,body,signal).then(response=>['Accepted','Retry','Revoked','Rejected'].includes(response?.capture_outcome)?response.capture_outcome:'Unsent');
}
/** 读取限量宿主响应供只读 opening 使用，不以管道写成功推断权限。
 * Args: pipe: 宿主管道；body: 不可变帧；signal: 取消信号。
 * Returns: 宿主 JSON 响应或 null。Raises: 无。
 */
export function sendCaptureResponse(pipe,body,signal){
 return new Promise(resolve=>{
  if(body.length>1048576||signal.aborted){resolve(null);return;}
  const socket=net.createConnection(pipe);let done=false,response='',responseBytes=0,deadline;
  const decoder=new TextDecoder('utf-8',{fatal:true});
  const finish=outcome=>{if(done)return;done=true;clearTimeout(deadline);signal.removeEventListener('abort',abort);socket.destroy();resolve(outcome);};
  const abort=()=>finish(null);signal.addEventListener('abort',abort,{once:true});
  deadline=setTimeout(abort,2000);
  socket.setTimeout(2000,abort);socket.on('error',abort);socket.on('close',abort);
  socket.on('connect',()=>socket.write(Buffer.concat([body,Buffer.from('\n')])));
  socket.on('data',chunk=>{
   responseBytes+=chunk.length;if(responseBytes>1048576){abort();return;}
   try{
    response+=decoder.decode(chunk,{stream:true});
    if(!response.includes('\n'))return;
    response+=decoder.decode();
    const value=JSON.parse(response.slice(0,response.indexOf('\n')));
    finish(value&&typeof value==='object'&&!Array.isArray(value)?value:null);
   }catch{abort();}
  });
 });
}
