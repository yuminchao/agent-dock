// 仅用于隔离真实 CLI 的本地模型探测，不接受外部连接，不记录请求正文。
const http = require('node:http');
const fs = require('node:fs');
const [portFile, resultFile] = process.argv.slice(2);
const seen = {personal:false,project:false,index:false,topicBody:false,requests:0};
const server = http.createServer((req,res)=>{
 let body=''; req.on('data',c=>body+=c); req.on('end',()=>{
 seen.requests++; if(req.url.includes('/v1/messages')||req.url.includes('/v1/responses')) {
 seen.personal = body.includes('NATIVE_PERSONAL_SUMMARY'); seen.project = body.includes('NATIVE_PROJECT_SUMMARY');
 seen.index = body.includes('NATIVE_TOPIC_INDEX'); seen.topicBody = body.includes('NATIVE_TOPIC_BODY_PRIVATE');
 }
 fs.writeFileSync(resultFile,JSON.stringify(seen));
 if(req.url.includes('/v1/responses')) {
  res.writeHead(200,{'Content-Type':'text/event-stream'});
  const message={id:'msg_local_fixture',type:'message',role:'assistant',content:[{type:'output_text',text:'LOCAL_REPLY',annotations:[]}]};
  for(const event of [{type:'response.created',response:{id:'resp_local',object:'response',status:'in_progress',output:[]}},{type:'response.output_item.added',output_index:0,item:{...message,content:[]}},{type:'response.output_text.delta',item_id:message.id,output_index:0,content_index:0,delta:'LOCAL_REPLY'},{type:'response.output_item.done',output_index:0,item:message},{type:'response.completed',response:{id:'resp_local',object:'response',status:'completed',output:[message],usage:{input_tokens:1,output_tokens:1,total_tokens:2}}}])res.write(`event: ${event.type}\ndata: ${JSON.stringify(event)}\n\n`);
  res.end();return;
 }
 res.setHeader('Content-Type','application/json');
 res.end(JSON.stringify(req.url.includes('count_tokens') ? {input_tokens:1} : {id:'msg_local_fixture',type:'message',role:'assistant',model:'local-fixture',content:[{type:'text',text:'LOCAL_REPLY'}],stop_reason:'end_turn',stop_sequence:null,usage:{input_tokens:1,output_tokens:1}}));
 });
});
server.listen(0,'127.0.0.1',()=>fs.writeFileSync(portFile,String(server.address().port)));
setTimeout(()=>{server.closeAllConnections();server.close();},20000).unref();
