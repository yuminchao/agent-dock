// 仅用于隔离真实 CLI 的本地模型探测，不接受外部连接，不记录请求正文。
const http = require('node:http');
const fs = require('node:fs');
const [portFile, resultFile] = process.argv.slice(2);
const seen = {personal:false,project:false,index:false,topicBody:false,requests:0};
const server = http.createServer((req,res)=>{
 let body=''; req.on('data',c=>body+=c); req.on('end',()=>{
 seen.requests++; if(req.url.includes('/v1/messages')) {
 seen.personal = body.includes('NATIVE_PERSONAL_SUMMARY'); seen.project = body.includes('NATIVE_PROJECT_SUMMARY');
 seen.index = body.includes('NATIVE_TOPIC_INDEX'); seen.topicBody = body.includes('NATIVE_TOPIC_BODY_PRIVATE');
 }
 fs.writeFileSync(resultFile,JSON.stringify(seen));
 res.setHeader('Content-Type','application/json');
 res.end(JSON.stringify(req.url.includes('count_tokens') ? {input_tokens:1} : {id:'msg_local_fixture',type:'message',role:'assistant',model:'local-fixture',content:[{type:'text',text:'LOCAL_REPLY'}],stop_reason:'end_turn',stop_sequence:null,usage:{input_tokens:1,output_tokens:1}}));
 });
});
server.listen(0,'127.0.0.1',()=>fs.writeFileSync(portFile,String(server.address().port)));
setTimeout(()=>{server.closeAllConnections();server.close();},20000).unref();
