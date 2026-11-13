// 隔离的原生 ConPTY fixture；仅通过 CLI 界面批准本 fixture 的唯一自有 hook。
import {createRequire} from 'node:module';
import {readFile,writeFile,mkdir} from 'node:fs/promises';
import path from 'node:path';
import http from 'node:http';
import {tmpdir} from 'node:os';
import {randomUUID,createHash} from 'node:crypto';
import {createReadStream} from 'node:fs';
import {setTimeout as delay} from 'node:timers/promises';
const require=createRequire('C:/Users/NUC/.codex/deps/agent-dock-dsh-tui/deepseek-harness-5329bef04d71e003ce07dd978d84dc2c4ab0795b/apps/cli/package.json');
const pty=require('node-pty');
const {Terminal}=require('C:/Users/NUC/.codex/deps/agent-dock-dsh-tui/deepseek-harness-5329bef04d71e003ce07dd978d84dc2c4ab0795b/node_modules/.pnpm/@xterm+headless@5.5.0/node_modules/@xterm/headless');
const config=JSON.parse(await readFile(process.argv[2],'utf8'));
const fixtureRoot=path.dirname(path.resolve(config.home));
if(!/^codex-native-conpty-\d+$/.test(path.basename(fixtureRoot))||
 path.resolve(config.home)!==path.join(path.resolve(tmpdir()),path.basename(fixtureRoot),'home')||
 path.resolve(config.cwd)!==path.join(fixtureRoot,'workspace'))throw Error('Only isolated fixture home/workspace may be approved');
await mkdir(config.home,{recursive:true});
const evidence={nativeConpty:true,trustViaNativeUi:false,requests:[],terminals:[]};
async function fileHash(file){const hash=createHash('sha256');for await(const chunk of createReadStream(file))hash.update(chunk);return hash.digest('hex');}
if(config.installedSource){evidence.sourceSha256=await fileHash(config.installedSource);evidence.copiedSha256=await fileHash(config.executable);if(evidence.sourceSha256!==evidence.copiedSha256)throw Error('Pinned CLI copy mismatch');}
const mock=http.createServer((req,res)=>{let text='';req.on('data',c=>text+=c);req.on('end',()=>{
 const body=JSON.parse(text||'{}');const mainTurn=Array.isArray(body.input)&&body.input.some(item=>item.role==='user'&&(typeof item.content==='string'?item.content===config.prompt:Array.isArray(item.content)&&item.content.some(part=>part.text===config.prompt)));evidence.requests.push({url:req.url,mainTurn,personal:text.includes('NATIVE_PERSONAL_SUMMARY'),project:text.includes('NATIVE_PROJECT_SUMMARY'),index:text.includes('NATIVE_TOPIC_INDEX'),topicBody:text.includes('NATIVE_TOPIC_BODY_PRIVATE')});
 res.writeHead(200,{'Content-Type':'text/event-stream'});const responseId='resp_'+randomUUID();const message={id:'msg_'+randomUUID(),type:'message',role:'assistant',content:[{type:'output_text',text:'CONPTY_LOCAL_REPLY',annotations:[]}]};
 for(const event of [{type:'response.created',response:{id:responseId,object:'response',status:'in_progress',output:[]}},{type:'response.output_item.added',output_index:0,item:{...message,content:[]}},{type:'response.output_text.delta',item_id:message.id,output_index:0,content_index:0,delta:'CONPTY_LOCAL_REPLY'},{type:'response.output_item.done',output_index:0,item:message},{type:'response.completed',response:{id:responseId,object:'response',status:'completed',output:[message],usage:{input_tokens:1,output_tokens:1,total_tokens:2}}}])res.write(`event: ${event.type}\ndata: ${JSON.stringify(event)}\n\n`);res.end();
});});await new Promise(resolve=>mock.listen(0,'127.0.0.1',resolve));
const args=[...config.args,'-c','model="synthetic-local"','-c','model_provider="localmock"','-c','model_providers.localmock.name="Local fixture"','-c',`model_providers.localmock.base_url="http://127.0.0.1:${mock.address().port}/v1"`,'-c','model_providers.localmock.wire_api="responses"','-c','model_providers.localmock.requires_openai_auth=false','-c','check_for_update_on_startup=false','-C',config.cwd];
if(args.some(arg=>/bypass|skip.trust/.test(arg)))throw Error('Forbidden trust bypass');
const baseEnv={SystemRoot:process.env.SystemRoot,COMSPEC:process.env.COMSPEC,PATH:path.dirname(process.execPath)+';'+process.env.SystemRoot+'\\System32',TEMP:config.home,TMP:config.home,USERPROFILE:config.home,CODEX_HOME:config.home,APPDATA:config.home,LOCALAPPDATA:config.home,TERM:'xterm-256color'};
let terminal,exited,exitPromise,vt,failed=false,output='';
/** 还原 VT 当前屏幕，避免把差分字节误认成可见文本。Args: 无。Returns: 屏幕文本。Raises: 无。 */
function screen(){if(!vt)return '';const b=vt.buffer.active;return Array.from({length:vt.rows},(_,i)=>b.getLine(b.viewportY+i)?.translateToString(true)??'').join('\n');}
let commandIndex=0;const commands=path.join(config.home,'fixture-commands.jsonl');await writeFile(commands,'');
const control=setInterval(async()=>{try{const rows=(await readFile(commands,'utf8')).split('\n').filter(Boolean);while(commandIndex<rows.length){const command=JSON.parse(rows[commandIndex++]);if(command.send&&terminal&&!exited)terminal.write(command.send);}await writeFile(path.join(config.home,'fixture-live.json'),JSON.stringify({exited,output,screen:screen()}));}catch{}},250);
/** 创建真实 ConPTY，子进程仅继承隔离环境。Args: endpoint: 本次认证端点或空。Returns: 初始化完成。Raises: 进程创建错误。 */
async function launch(endpoint){
 output='';exited=false;vt=new Terminal({cols:120,rows:40,allowProposedApi:true});
 terminal=pty.spawn(config.executable,args,{cwd:config.cwd,env:{...baseEnv,...(endpoint?{AGENT_DOCK_EVENT_PIPE:endpoint}:{})},cols:120,rows:40,name:'xterm-256color'});
 vt.onData(data=>terminal.write(data));terminal.onData(chunk=>{output+=chunk;vt.write(chunk);});
 exitPromise=new Promise(resolve=>terminal.onExit(event=>{exited=true;evidence.terminals.push({event,output});resolve(event);if(failed){clearInterval(control);mock.close();process.exit(1);}}));
}
/** 等待可见状态，观察超时只记录 Pending，不杀 CLI。Args: predicate/label/limit: 条件与期限。Returns: 条件成立。Raises: 退出或待处理状态。 */
async function until(predicate,label,limit=30000){const deadline=Date.now()+limit;while(!predicate()){if(exited)throw Error('CLI exited during '+label);if(Date.now()>=deadline){await writeFile(config.resultFile,JSON.stringify({...evidence,pending:label,output},null,2));throw Error('Pending '+label+'; fixture remains available');}await delay(50);}}
/** 输入 fixture 按键并等待原生解析。Args: value: 按键。Returns: 已发出。Raises: ConPTY 错误。 */
async function send(value){terminal.write(value);await delay(250);}
/** 经原生退出命令结束当前 fixture。Args: 无。Returns: 正常退出。Raises: 非零退出。 */
async function quit(){await send('/quit');await send('\r');const event=await exitPromise;if(event.exitCode!==0)throw Error('CLI exit '+event.exitCode);}
/** 观察宿主确认文件，不枚举会话目录。Args: file: 已知 fixture 路径。Returns: 是否存在。Raises: 无。 */
async function exists(file){try{await readFile(file);return true;}catch{return false;}}
try{
 if(config.provisionTrust){
  await launch();await until(()=>screen().includes('Folder access')&&output.includes('v0.157.1'),'fixture folder review');await send('\r');
  await until(()=>screen().includes('Hooks need review')&&screen().includes('1 hook is new or changed'),'single owned hook review');await send('\r');
  await until(()=>screen().includes('requires Administrator permissions'),'native sandbox onboarding');
  await send('\x1b');
  await send('\r');await until(()=>screen().includes('SessionStart hooks')&&screen().includes('agent_dock_hook')&&screen().includes('forward_hook'),'owned hook details');
  await send('t');await until(()=>screen().includes('Trusted'),'native trust confirmation');evidence.trustViaNativeUi=true;
  await send('\x1b');await send('\x1b');await quit();
 }
 let endpoint;for(let i=0;i<600;i++){try{endpoint=(await readFile(config.endpointFile,'utf8')).trim();if(endpoint)break;}catch{}await delay(25);}if(!endpoint)throw Error('No native broker endpoint');
 await launch(endpoint);
 await until(()=>screen().includes('synthetic-local')&&screen().includes('Ask Codex to do anything'),'TUI prompt ready');
 await send(config.prompt??'SYNTHETIC_CONPTY_PROMPT');await send('\r');
 const deadline=Date.now()+30000;while(!await exists(config.nativeReadyFile)){if(exited||Date.now()>=deadline)throw Error('No authenticated native source opening');await delay(50);}
 await until(()=>screen().includes('CONPTY_LOCAL_REPLY'),'local response');
 const capturedDeadline=Date.now()+30000;while(!await exists(config.capturedReadyFile)){if(exited||Date.now()>=capturedDeadline)throw Error('No host-captured assistant frontier');await delay(50);}
 await quit();if(config.installedSource){evidence.sourceUnchangedAfterRun=await fileHash(config.installedSource)===evidence.sourceSha256;if(!evidence.sourceUnchangedAfterRun)throw Error('Installed source changed during fixture');}await writeFile(config.resultFile,JSON.stringify(evidence,null,2));mock.close();clearInterval(control);process.exit(0);
}catch(error){failed=true;await writeFile(config.resultFile,JSON.stringify({...evidence,error:String(error),output},null,2));console.error(String(error));if(exited){mock.close();clearInterval(control);process.exit(1);}else console.error('Use fixture-commands.jsonl to exit normally');}
