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
if(!config.installedSource||path.resolve(config.executable)!==path.join(fixtureRoot,'app','codex.exe'))throw Error('Pinned copied executable required');
await mkdir(config.home,{recursive:true});
const evidence={nativeConpty:true,trustViaNativeUi:false,requests:[],terminals:[]};
async function fileHash(file){const hash=createHash('sha256');for await(const chunk of createReadStream(file))hash.update(chunk);return hash.digest('hex');}
if(config.installedSource){evidence.sourceSha256=await fileHash(config.installedSource);evidence.copiedSha256=await fileHash(config.executable);if(evidence.sourceSha256!==evidence.copiedSha256)throw Error('Pinned CLI copy mismatch');}
const expectedReads=[{name:'lesson.md',marker:'TOOLS_LESSON_BODY_PRIVATE'},{name:'adr/0001-fixture.md',marker:'TOOLS_ADR_BODY_PRIVATE'}];
let readIndex=0,pendingCall;
/** 从真实模型请求定义解析唯一正式读取工具。Args: tools: 模型工具数组。Returns: 工具名称与可选命名空间。Raises: 未发现唯一读取工具。 */
function readTool(tools){
 const found=[];
 for(const tool of tools??[]){
  if(tool.type==='function'&&/(?:^|__)memory_read$/.test(tool.name))found.push({name:tool.name});
  if(tool.type==='namespace')for(const nested of tool.tools??[])if(nested.type==='function'&&/(?:^|__)memory_read$/.test(nested.name))found.push({name:nested.name,namespace:tool.name});
 }
 if(found.length!==1)throw Error('Expected exactly one actual memory_read definition: '+JSON.stringify(tools));
 return found[0];
}
/** 仅识别当前调用的单次原生读取许可页。Args: visible/call/expectedName/approved: 当前 VT、调用、文件名和已确认集合。Returns: 是否可按 Enter。Raises: 无。 */
function mayApproveRead(visible,call,expectedName,approved){
 if(!call||typeof call.call_id!=='string'||approved.has(call.call_id)||!expectedName)return false;
 let argumentsValue;try{argumentsValue=JSON.parse(call.arguments);}catch{return false;}
 if(argumentsValue.scope!=='project'||argumentsValue.name!==expectedName)return false;
 const lines=visible.split('\n').map(line=>line.trim());
 const header='Allow the agent_dock_memory MCP server to run tool "memory_read"?';
 if(lines.filter(line=>line.startsWith('Allow the ')).length!==1||!lines.includes(header))return false;
 const names=lines.filter(line=>line.startsWith('name:'));
 const scopes=lines.filter(line=>line.startsWith('scope:'));
 if(names.length!==1||names[0]!==`name: ${expectedName}`||scopes.length!==1||scopes[0]!=='scope: project')return false;
 // 背景中的用户 prompt 也含 ›；只校验许可页内 header 后的选择行。
 const choices=lines.slice(lines.indexOf(header)+1).filter(line=>line.startsWith('›'));
 return choices.length===1&&/^› 1\. Allow +Run the tool and continue$/.test(choices[0])&&lines.includes('enter to submit | esc to cancel');
}
const approvedCalls=new Set();
/** 在严格可见页匹配后确认当前调用一次，不选择持久授权。Args: 无。Returns: 已发送或未匹配。Raises: ConPTY 错误。 */
async function approvePendingRead(){
 const visible=screen();const call=pendingCall;const expected=expectedReads[readIndex]?.name;
 if(!mayApproveRead(visible,call,expected,approvedCalls))return false;
 approvedCalls.add(call.call_id);
 evidence.nativeApprovals??=[];evidence.nativeApprovals.push({call_id:call.call_id,server:'agent_dock_memory',tool:'memory_read',scope:'project',name:expected,choice:'Allow',screen:visible});
 await send('\r');return true;
}
/** 输出模型 Responses SSE，每个调用仅请求一个真实 bridge 工具。Args: res/item: HTTP响应与模型输出。Returns: 无。Raises: HTTP错误。 */
function respond(res,item){
 const responseId='resp_'+randomUUID();res.writeHead(200,{'Content-Type':'text/event-stream'});
 const events=[{type:'response.created',response:{id:responseId,object:'response',status:'in_progress',output:[]}},{type:'response.output_item.added',output_index:0,item:item.type==='function_call'?{...item,arguments:''}:{...item,content:[]}}];
 if(item.type==='function_call')events.push({type:'response.function_call_arguments.delta',item_id:item.id,output_index:0,delta:item.arguments});
 else events.push({type:'response.output_text.delta',item_id:item.id,output_index:0,content_index:0,delta:'CONPTY_LOCAL_REPLY'});
 events.push({type:'response.output_item.done',output_index:0,item},{type:'response.completed',response:{id:responseId,object:'response',status:'completed',output:[item],usage:{input_tokens:1,output_tokens:1,total_tokens:2}}});
 for(const event of events)res.write(`event: ${event.type}\ndata: ${JSON.stringify(event)}\n\n`);res.end();
}
const mock=http.createServer((req,res)=>{let text='';req.on('data',c=>text+=c);req.on('end',()=>{try{
 const body=JSON.parse(text||'{}');
 const mainTurn=Array.isArray(body.input)&&body.input.some(item=>item.role==='user'&&(typeof item.content==='string'?item.content===config.prompt:Array.isArray(item.content)&&item.content.some(part=>part.text===config.prompt)));
 const record={url:req.url,mainTurn,personal:text.includes('NATIVE_PERSONAL_SUMMARY'),project:text.includes('NATIVE_PROJECT_SUMMARY'),index:text.includes('NATIVE_TOPIC_INDEX'),lesson:text.includes(expectedReads[0].marker),adr:text.includes(expectedReads[1].marker)};
 evidence.requests.push(record);
 if(!mainTurn)throw Error('Unexpected auxiliary model request');
 if(evidence.requests.length===1&&(!record.personal||!record.project||!record.index||record.lesson||record.adr))throw Error('Opening must contain summaries/index only');
 if(pendingCall){
  const result=body.input.find(item=>item.type==='function_call_output'&&item.call_id===pendingCall.call_id);
  if(!result||!JSON.stringify(result.output).includes(expectedReads[readIndex].marker))throw Error('Expected actual MCP tool output for '+expectedReads[readIndex].name);
  evidence.completedReads??=[];evidence.completedReads.push({name:expectedReads[readIndex].name,call_id:pendingCall.call_id,output:result.output});readIndex++;pendingCall=null;
 }
 if(readIndex<expectedReads.length){
  const actual=readTool(body.tools);evidence.actualReadTool=actual;
  pendingCall={id:'fc_'+randomUUID(),call_id:'call_'+randomUUID(),type:'function_call',...actual,arguments:JSON.stringify({scope:'project',name:expectedReads[readIndex].name})};
  respond(res,pendingCall);
 }else respond(res,{id:'msg_'+randomUUID(),type:'message',role:'assistant',content:[{type:'output_text',text:'CONPTY_LOCAL_REPLY',annotations:[]}]});
 }catch(error){evidence.mockError=String(error);res.writeHead(500,{'Content-Type':'application/json'});res.end(JSON.stringify({error:{message:String(error)}}));}});});
await new Promise(resolve=>mock.listen(0,'127.0.0.1',resolve));
const args=[...config.args,'-c','model="synthetic-local"','-c','model_provider="localmock"','-c','model_providers.localmock.name="Local fixture"','-c',`model_providers.localmock.base_url="http://127.0.0.1:${mock.address().port}/v1"`,'-c','model_providers.localmock.wire_api="responses"','-c','model_providers.localmock.requires_openai_auth=false','-c','check_for_update_on_startup=false','-C',config.cwd];
if(args.some(arg=>/bypass|skip.trust/.test(arg)))throw Error('Forbidden trust bypass');
const baseEnv={SystemRoot:process.env.SystemRoot,COMSPEC:process.env.COMSPEC,PATH:path.dirname(process.execPath)+';'+process.env.SystemRoot+'\\System32',TEMP:config.home,TMP:config.home,HOME:config.home,XDG_CONFIG_HOME:config.home,XDG_DATA_HOME:config.home,XDG_CACHE_HOME:config.home,XDG_STATE_HOME:config.home,USERPROFILE:config.home,CODEX_HOME:config.home,APPDATA:config.home,LOCALAPPDATA:config.home,TERM:'xterm-256color'};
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
async function until(predicate,label,limit=30000){const deadline=Date.now()+limit;while(!await predicate()){if(exited)throw Error('CLI exited during '+label);if(Date.now()>=deadline){await writeFile(config.resultFile,JSON.stringify({...evidence,pending:label,output},null,2));throw Error('Pending '+label+'; fixture remains available');}await delay(50);}}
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
 await until(async()=>{await approvePendingRead();return screen().includes('CONPTY_LOCAL_REPLY');},'local response');
 const capturedDeadline=Date.now()+30000;while(!await exists(config.capturedReadyFile)){if(exited||Date.now()>=capturedDeadline)throw Error('No host-captured assistant frontier');await delay(50);}
 await quit();if(readIndex!==2||evidence.nativeApprovals?.length!==2||evidence.mockError)throw Error('Both actual MCP reads must complete');if(config.installedSource){evidence.sourceUnchangedAfterRun=await fileHash(config.installedSource)===evidence.sourceSha256;if(!evidence.sourceUnchangedAfterRun)throw Error('Installed source changed during fixture');}await writeFile(config.resultFile,JSON.stringify(evidence,null,2));mock.close();clearInterval(control);process.exit(0);
}catch(error){failed=true;await writeFile(config.resultFile,JSON.stringify({...evidence,error:String(error),output},null,2));console.error(String(error));if(exited){mock.close();clearInterval(control);process.exit(1);}else console.error('Use fixture-commands.jsonl to exit normally');}
