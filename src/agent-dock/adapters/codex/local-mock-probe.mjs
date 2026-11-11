// 真实CLI的隔离协议探针；exec仅用于测试，不作为产品交互入口。
import {mkdtemp,mkdir,readFile,rm} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import path from 'node:path';
import http from 'node:http';
import net from 'node:net';
import {spawn} from 'node:child_process';
import {randomUUID} from 'node:crypto';
import {fileURLToPath} from 'node:url';
import {openingConfig} from './opening-config.mjs';

const executable=process.argv[2];
if(!executable||!path.isAbsolute(executable))throw Error('Absolute native CLI required');
const codexFixtureHome=await mkdtemp(path.join(tmpdir(),'agent-dock-codex-official-'));
const workspace=path.join(codexFixtureHome,'workspace');await mkdir(workspace);
const frames=[];let requests=0,openingInModelRequest=false,hookExposedToModel=false;
const pipe='\\\\.\\pipe\\agent-dock-probe-'+randomUUID();
const source=net.createServer(socket=>{let text='';socket.on('data',c=>{text+=c;if(!text.includes('\n'))return;frames.push(JSON.parse(text));socket.end(JSON.stringify({opening:{personal_summary:'SYNTHETIC_PERSONAL_MEMORY',project_summary:'SYNTHETIC_PROJECT_MEMORY',notes:[]}})+'\n');});});
await new Promise(resolve=>source.listen(pipe,resolve));
const mock=http.createServer((req,res)=>{let body='';req.on('data',c=>body+=c);req.on('end',()=>{
 requests++;
 openingInModelRequest=body.includes('SYNTHETIC_PERSONAL_MEMORY')&&body.includes('SYNTHETIC_PROJECT_MEMORY');
 hookExposedToModel=JSON.stringify(JSON.parse(body).tools).includes('forward_hook');
 res.writeHead(200,{'Content-Type':'text/event-stream'});
 const msg={id:'msg_synthetic_local',type:'message',role:'assistant',content:[{type:'output_text',text:'SYNTHETIC_LOCAL_REPLY',annotations:[]}]};
 for(const event of [{type:'response.created',response:{id:'resp_synthetic_local',object:'response',status:'in_progress',output:[]}},{type:'response.output_item.added',output_index:0,item:{...msg,content:[]}},{type:'response.output_text.delta',item_id:msg.id,output_index:0,content_index:0,delta:'SYNTHETIC_LOCAL_REPLY'},{type:'response.output_item.done',output_index:0,item:msg},{type:'response.completed',response:{id:'resp_synthetic_local',object:'response',status:'completed',output:[msg],usage:{input_tokens:1,output_tokens:1,total_tokens:2}}}])res.write(`event: ${event.type}\ndata: ${JSON.stringify(event)}\n\n`);
 res.end();
});});
await new Promise(resolve=>mock.listen(0,'127.0.0.1',resolve));
try{
 const address=mock.address();
 const args=['--no-daemon','-c','model="synthetic-local"','-c','model_provider="localmock"','-c','model_providers.localmock.name="Synthetic local mock"','-c',`model_providers.localmock.base_url="http://127.0.0.1:${address.port}/v1"`,'-c','model_providers.localmock.wire_api="responses"','-c','model_providers.localmock.requires_openai_auth=false','-c','model_providers.localmock.env_key="SYNTHETIC_LOCAL_KEY"','-c','check_for_update_on_startup=false'];
 const mcp=fileURLToPath(new URL('./hook-mcp.mjs',import.meta.url));
 args.push(...openingConfig(process.execPath,mcp));
 args.push('-c','shell_environment_policy.inherit="all"');
 args.push('exec','--json','--skip-git-repo-check','-C',workspace,'SYNTHETIC_LOCAL_PROMPT');
 const env={SystemRoot:process.env.SystemRoot,COMSPEC:process.env.COMSPEC,PATH:path.dirname(process.execPath)+';'+process.env.SystemRoot+'\\System32',TEMP:codexFixtureHome,TMP:codexFixtureHome,USERPROFILE:codexFixtureHome,CODEX_HOME:codexFixtureHome,SYNTHETIC_LOCAL_KEY:'dummy-local-only',AGENT_DOCK_EVENT_PIPE:pipe};
 const child=spawn(executable,args,{env,stdio:['ignore','pipe','pipe']});let out='',err='';child.stdout.on('data',c=>out+=c);child.stderr.on('data',c=>err+=c);
 const timer=setTimeout(()=>child.kill(),45000);
 const exit=await new Promise((resolve,reject)=>{child.on('error',reject);child.on('exit',resolve);});clearTimeout(timer);
 const transcript=frames.find(f=>typeof f.event.native_event.transcript_path==='string')?.event.native_event.transcript_path;
 let records=[];
 if(transcript&&path.resolve(transcript).startsWith(path.resolve(codexFixtureHome)+path.sep)){
  const text=await readFile(transcript,'utf8');records=text.split('\n').filter(Boolean).map(s=>JSON.parse(s));
 }
 console.log(JSON.stringify({fixture_origin:'synthetic; actual CLI with loopback provider',exit,requests,openingInModelRequest,hookExposedToModel,events:frames.map(f=>({event:f.event.native_event.hook_event_name,hasTranscript:typeof f.event.native_event.transcript_path==='string',hasTurnId:typeof f.event.native_event.turn_id==='string',source:f.event.native_event.source})),sessionMetaSchema:records.filter(r=>r.type==='session_meta').map(r=>({keys:Object.keys(r.payload),rowTimestamp:r.timestamp,metadataTimestamp:r.payload.timestamp,cli_version:r.payload.cli_version,source:r.payload.source,hasId:typeof r.payload.id==='string',hasTimestamp:typeof r.payload.timestamp==='string',hasCwd:typeof r.payload.cwd==='string'})),recordSchema:records.map(r=>({type:r.type,ordinal:r.ordinal,payloadType:r.payload?.type,role:r.payload?.role,id:r.payload?.id,metadata:r.metadata,hasSourceTimestamp:typeof r.timestamp==='string'})),stderr:err.slice(0,1000)},null,2));
 if(exit!==0||requests!==1||!openingInModelRequest||!frames.some(f=>f.event.native_event.hook_event_name==='SessionStart'))throw Error('Official hook probe failed');
}finally{await new Promise(resolve=>source.close(resolve));await new Promise(resolve=>mock.close(resolve));await rm(codexFixtureHome,{recursive:true,force:true,maxRetries:8,retryDelay:250});}
