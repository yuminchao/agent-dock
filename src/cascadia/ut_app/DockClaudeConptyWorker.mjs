// 仅启动固定副本的 Claude 原生交互 ConPTY；未知界面保留原始证据等待人工检查。
import {createRequire} from 'node:module';
import {execFile} from 'node:child_process';
import {promisify} from 'node:util';
import {readFile,writeFile,mkdir} from 'node:fs/promises';
import {createReadStream} from 'node:fs';
import {createHash,randomUUID} from 'node:crypto';
import path from 'node:path';
import {tmpdir} from 'node:os';
import http from 'node:http';
import {setTimeout as delay} from 'node:timers/promises';
const require=createRequire('C:/Users/NUC/.codex/deps/agent-dock-dsh-tui/deepseek-harness-5329bef04d71e003ce07dd978d84dc2c4ab0795b/apps/cli/package.json');
const pty=require('node-pty');
const {Terminal}=require('C:/Users/NUC/.codex/deps/agent-dock-dsh-tui/deepseek-harness-5329bef04d71e003ce07dd978d84dc2c4ab0795b/node_modules/.pnpm/@xterm+headless@5.5.0/node_modules/@xterm/headless');
const config=JSON.parse(await readFile(process.argv[2],'utf8'));
const root=path.dirname(path.resolve(config.home));
if(!/^claude-native-conpty-\d+$/.test(path.basename(root))||root!==path.join(path.resolve(tmpdir()),path.basename(root))||path.resolve(config.home)!==path.join(root,'home')||path.resolve(config.cwd)!==path.join(root,'workspace')||path.resolve(config.executable)!==path.join(root,'app','claude.exe'))throw Error('Only fixture-owned paths accepted');
for(const key of ['endpointFile','nativeReadyFile','capturedReadyFile','resultFile'])if(path.dirname(path.resolve(config[key]))!==root)throw Error('Evidence path outside fixture');
for(const dir of ['home','home/config','home/roaming','home/local','home/xdg','home/temp'])await mkdir(path.join(root,dir),{recursive:true});
/** 为新隔离配置预置介绍 UI 偏好，不覆盖 CLI 已保存的配置与正常信任决策。
 * Args: configDirectory: 已验证的 fixture CLAUDE_CONFIG_DIR。
 * Returns: 是否首次创建。Raises: 除已存在外的文件写入错误。
 */
async function provisionIntroduction(configDirectory){
 try{await writeFile(path.join(configDirectory,'.claude.json'),JSON.stringify({hasCompletedOnboarding:true,theme:'dark'}),{flag:'wx'});return true;}
 catch(error){if(error.code==='EEXIST')return false;throw error;}
}
const introductionProfileCreated=await provisionIntroduction(path.join(config.home,'config'));
const evidence={nativeConpty:true,requests:[],terminals:[],actions:[],introductionProfileCreated};
/** 计算固定客户端摘要。Args: file: 文件。Returns: SHA256。Raises: 文件读取错误。 */
async function hash(file){const h=createHash('sha256');for await(const b of createReadStream(file))h.update(b);return h.digest('hex');}
evidence.sourceSha256=await hash(config.installedSource);evidence.copiedSha256=await hash(config.executable);if(evidence.sourceSha256!==evidence.copiedSha256)throw Error('Pinned executable mismatch');
/** 区分原生主轮和固定版本标题辅助请求，不按记忆 marker 选择请求。
 * Args: body: 合成模型请求；prompt: 本轮唯一 fixture 输入。
 * Returns: 独立主轮/标题/包含输入标志。Raises: 无。
 */
function classifyFixtureRequest(body,prompt){
 const texts=Array.isArray(body.messages)?body.messages.filter(m=>m.role==='user').flatMap(m=>typeof m.content==='string'?[m.content]:Array.isArray(m.content)?m.content.filter(p=>p.type==='text'&&typeof p.text==='string').map(p=>p.text):[]):[];
 return {mainTurn:texts.some(text=>text===prompt),titleRequest:texts.some(text=>text.replace(/\r\n/g,'\n').startsWith('<session>\n'+prompt+'\n</session>\n\nWrite the title in ')),containsFixturePrompt:texts.some(text=>text.includes(prompt))};
}
const mock=http.createServer((req,res)=>{let raw='';req.on('data',b=>{raw+=b;});req.on('end',()=>{
 const body=JSON.parse(raw||'{}'),classification=classifyFixtureRequest(body,config.prompt);
 evidence.requests.push({url:req.url,...classification,atMs:Date.now(),model:body.model,maxTokens:body.max_tokens,stream:body.stream===true,outputFormatType:body.output_config?.format?.type??body.output_format?.type??null,messages:Array.isArray(body.messages)?body.messages.map(m=>({role:m.role,textLengths:typeof m.content==='string'?[m.content.length]:Array.isArray(m.content)?m.content.filter(p=>typeof p.text==='string').map(p=>p.text.length):[]})):[],personal:raw.includes('NATIVE_PERSONAL_SUMMARY'),project:raw.includes('NATIVE_PROJECT_SUMMARY'),index:raw.includes('NATIVE_TOPIC_INDEX'),topicBody:raw.includes('NATIVE_TOPIC_BODY_PRIVATE')});
 if(req.url.includes('count_tokens')){res.writeHead(200,{'Content-Type':'application/json'});res.end('{"input_tokens":1}');return;}
 const replyText=classification.titleRequest?JSON.stringify({title:'Synthetic fixture session'}):'CLAUDE_CONPTY_LOCAL_REPLY';
 const message={id:'msg_'+randomUUID(),type:'message',role:'assistant',model:'claude-sonnet-4-6',content:[{type:'text',text:replyText}],stop_reason:'end_turn',stop_sequence:null,usage:{input_tokens:1,output_tokens:1}};
 if(!body.stream){res.writeHead(200,{'Content-Type':'application/json'});res.end(JSON.stringify(message));return;}
 res.writeHead(200,{'Content-Type':'text/event-stream'});
 for(const e of [{type:'message_start',message:{...message,content:[],stop_reason:null}},{type:'content_block_start',index:0,content_block:{type:'text',text:''}},{type:'content_block_delta',index:0,delta:{type:'text_delta',text:replyText}},{type:'content_block_stop',index:0},{type:'message_delta',delta:{stop_reason:'end_turn',stop_sequence:null},usage:{output_tokens:1}},{type:'message_stop'}])res.write(`event: ${e.type}\ndata: ${JSON.stringify(e)}\n\n`);res.end();
});});await new Promise(r=>mock.listen(0,'127.0.0.1',r));
// 严格 allowlist：不继承真实 auth、代理、NODE_OPTIONS 或任何用户 CLI 配置。
const env={SystemRoot:process.env.SystemRoot,COMSPEC:process.env.COMSPEC,PATH:path.dirname(process.execPath)+';'+process.env.SystemRoot+'\\System32',HOME:config.home,USERPROFILE:config.home,CLAUDE_CONFIG_DIR:path.join(config.home,'config'),APPDATA:path.join(config.home,'roaming'),LOCALAPPDATA:path.join(config.home,'local'),XDG_CONFIG_HOME:path.join(config.home,'xdg'),XDG_DATA_HOME:path.join(config.home,'xdg'),XDG_CACHE_HOME:path.join(config.home,'xdg'),TEMP:path.join(config.home,'temp'),TMP:path.join(config.home,'temp'),TERM:'xterm-256color',ANTHROPIC_API_KEY:'fixture-local-only',ANTHROPIC_BASE_URL:`http://127.0.0.1:${mock.address().port}`,CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC:'1',DISABLE_AUTOUPDATER:'1',DISABLE_UPDATES:'1'};
for(const flag of ['--mcp-config','--plugin-dir']){const i=config.args.indexOf(flag);if(i<0||typeof config.args[i+1]!=='string'||!path.resolve(config.args[i+1]).startsWith(root+path.sep))throw Error('Only fixture-owned MCP/plugin accepted');}
const args=[config.prompt,...config.args,'--debug-file',path.join(root,path.basename(config.resultFile)+'.cli-debug.log'),'--setting-sources','','--strict-mcp-config','--tools',''];
if(args.some(a=>/dangerously|bypass|skip.*permission|^--print$|^-p$/.test(a)))throw Error('Forbidden CLI mode');
let terminal,output='',exited=false,failed=false,controlInFlight=false;
const approvalState={screen:null,stableSince:0,attempts:new Map()};
const vt=new Terminal({cols:120,rows:40,allowProposedApi:true});
/** 获取解析后的当前 VT 屏幕。Args: 无。Returns: 可见文本。Raises: 无。 */
function screen(){const b=vt.buffer.active;return Array.from({length:vt.rows},(_,i)=>b.getLine(b.viewportY+i)?.translateToString(true)??'').join('\n');}
/** 记录失败仍保留自有进程。Args: label: 状态。Returns: 无。Raises: 文件错误。 */
async function save(label){await writeFile(config.resultFile,JSON.stringify({...evidence,pending:label,output,screen:screen(),cursorLine:cursorLine(),cursorPosition:cursorPosition(),pid:terminal?.pid},null,2));}
/** 等待显式边界，不从 ANSI 推导历史。Args: predicate/label: 条件说明。Returns: 无。Raises: 待处理或进程退出。 */
async function until(predicate,label){const end=Date.now()+45000;while(!await predicate()){if(exited)throw Error('CLI exited during '+label);if(Date.now()>end){await save(label);throw Error('Pending '+label);}await delay(50);}}
/** 检查宿主创建的可信收据文件。Args: file: 文件。Returns: 存在。Raises: 无。 */
async function exists(file){try{await readFile(file);return true;}catch{return false;}}
const commands=path.join(root,path.basename(config.resultFile)+'.commands.jsonl');await writeFile(commands,'');let commandIndex=0;
/** 仅允许精确原生输入栏且无已知对话框时退出，未知界面保持 Pending。
 * Args: text: 解析后屏幕；value: 输入栏内容；cursorLine: 当前光标所在行。
 * Returns: 是否符合已审查的原生输入状态。Raises: 无。
 */
function inputReady(text,value,cursorLine,position,cwd){
 if(/Do you|Enter to confirm|Esc to cancel|trust this|trust the|Yes,|No,|Choose|Select|permission required|Allow once|Allow always/i.test(text))return false;
 const expected='❯'+(value?' '+value:''),lines=text.split('\n');
 const matches=line=>typeof line==='string'&&line.replace(/\u00a0/g,' ').trim()===expected;
 if(matches(cursorLine)&&lines.some(matches)&&!text.includes('  /exit '))return true;
 // 固定版本 fullscreen 动画会将物理 cursor 停在输入框上方空白行。
 const rule='─'.repeat(120);
 const completion=[
  '  /exit                         Exit the CLI',
  '  /context                      Visualize current context usage as a colored grid',
  "  /doctor                       Health-check the user's Claude Code setup and fix issues: diagnose installation health",
  '                                — what the `claude doctor` terminal diagnostics cover — from local data (duplicate or…'];
 if(value==='/exit'&&position?.buffer==='alternate'&&position.row>=32&&position.row<=39&&position.column>=0&&position.column<120&&lines.length===40&&lines[1].includes('Claude Code v2.1.283')&&typeof cwd==='string'&&lines[3].endsWith(cwd)&&
  completion.every((line,i)=>lines[32+i]===line)&&lines[36]===rule&&matches(lines[37])&&lines[38]===rule&&lines[39]==='  ⏵⏵ auto mode on (shift+tab to cycle)'&&cursorLine===lines[position.row])return true;
 return position?.buffer==='alternate'&&position.row===35&&position.column===119&&cursorLine===''&&lines.length===40&&
  lines[1].includes('Claude Code v2.1.283')&&typeof cwd==='string'&&lines[3].endsWith(cwd)&&
  lines[35]===''&&lines[36]===rule&&matches(lines[37])&&lines[38]===rule&&
  lines[39]==='  ⏵⏵ auto mode on (shift+tab to cycle) · ← for agents';
}
/** 读取实际光标所在行。Args: 无。Returns: 光标行文本。Raises: 无。 */
/** 记录实际 VT 光标证据。Args: 无。Returns: 位置及 buffer。Raises: 无。 */
function cursorPosition(){const b=vt.buffer.active;return {row:b.cursorY,column:b.cursorX,buffer:b.type};}
function cursorLine(){const b=vt.buffer.active;return b.getLine(b.baseY+b.cursorY)?.translateToString(true)??'';}
/** 验证控制记录绑定唯一 fixture 及当前完整屏幕。
 * Args: command: 控制记录；current: 完整 VT 屏幕；fixture: 根目录。
 * Returns: 是否可以发送。Raises: 无。
 */
function commandMatches(command,current,fixture){return typeof command.fixtureRoot==='string'&&path.resolve(command.fixtureRoot)===fixture&&typeof command.expectedScreen==='string'&&command.expectedScreen.length>0&&current===command.expectedScreen&&typeof command.send==='string';}
/** 仅匹配 Root 已审查的完整正常确认页面，绑定唯一空 workspace 或精确假 key。
 * Args: text/cursor: 当前完整 VT 屏幕及光标行；cwd: 唯一 fixture 项目路径。
 * Returns: 下一枚正常按键或空。Raises: 无。
 */
function approvedOnboardingAction(text,cursor,cwd){
 const lines=text.split('\n').map(l=>l.trim()).filter(Boolean);
 const rule='─'.repeat(120),footer='Enter to confirm · Esc to cancel';
 const trust=[rule,'Accessing workspace:',cwd,'Quick safety check: Is this a project you created or one you trust? (Like your own code, a well-known open source',"project, or work from your team). If not, take a moment to review what's in this folder first.","Claude Code'll be able to read, edit, and execute files here.",'Security guide'];
 const key=[rule,'Detected a custom API key in your environment','ANTHROPIC_API_KEY: sk-ant-...fixture-local-only','Do you want to use this API key?'];
 const variants=[
  {base:trust,options:['❯ No, exit','Yes, I trust this folder'],send:'\x1b[B'},
  {base:trust,options:['No, exit','❯ Yes, I trust this folder'],send:'\r'},
  {base:key,options:['Yes','❯ No (recommended)'],send:'\x1b[A'},
  {base:key,options:['❯ Yes','No (recommended)'],send:'\r'}];
 for(const v of variants){const expected=[...v.base,...v.options,footer];if(JSON.stringify(lines)===JSON.stringify(expected)&&[footer,...v.options].includes(cursor.trim()))return v.send;}
 return '';
}
/** 已知页面稳定后才发送，原屏幕未变时最多重试三次，避免启动输入尚未就绪。
 * Args: state: 独立状态；current: 完整屏幕；key: 已校验正常按键；now: 单调时间。
 * Returns: 本次发送序号，零表示不发送。Raises: 无。
 */
function approvalAttempt(state,current,key,now){
 if(state.screen!==current){state.screen=current;state.stableSince=now;return 0;}
 if(!key||now-state.stableSince<500)return 0;
 const previous=state.attempts.get(current);
 if(previous&&(previous.count>=4||now-previous.sentAt<750))return 0;
 const count=(previous?.count??0)+1;state.attempts.set(current,{count,sentAt:now});return count;
}
const control=setInterval(async()=>{
 if(controlInFlight)return;
 controlInFlight=true;
 try{
  if(terminal&&!exited&&!failed){
   const current=screen(),cursor=cursorLine(),key=approvedOnboardingAction(current,cursor,config.cwd);
   const attempt=approvalAttempt(approvalState,current,key,performance.now());
   // 等待期间页面或光标可能变化，发送前再次验证完整当前状态。
   if(attempt&&screen()===current&&approvedOnboardingAction(screen(),cursorLine(),config.cwd)===key){
    evidence.actions.push({fixtureRoot:root,expectedScreen:current,cursorLine:cursorLine(),send:key,automaticNativeApproval:true,attempt,retry:attempt-1});
    terminal.write(key);await save('normal fixture confirmation');
   }
  }
  const rows=(await readFile(commands,'utf8')).split('\n').filter(Boolean);
  while(commandIndex<rows.length){const c=JSON.parse(rows[commandIndex++]);if(commandMatches(c,screen(),root)&&terminal&&!exited){evidence.actions.push({expectedScreen:c.expectedScreen,send:c.send});terminal.write(c.send);}}
  await writeFile(config.resultFile+'.live',JSON.stringify({screen:screen(),cursorLine:cursorLine(),cursorPosition:cursorPosition(),pid:terminal?.pid,exited}));
 }catch{}finally{controlInFlight=false;}
},250);
try{
 const version=await promisify(execFile)(config.executable,['--version'],{cwd:config.cwd,env,windowsHide:true,timeout:10000,maxBuffer:4096});
 evidence.version=version.stdout.trim();if(!/^2\.1\.283(?: \(Claude Code\))?$/.test(evidence.version))throw Error('Unexpected fixed Claude version: '+evidence.version);
 let endpoint='';await until(async()=>{try{endpoint=(await readFile(config.endpointFile,'utf8')).trim();return /^\\\\\.\\pipe\\agent-dock-[a-zA-Z0-9-]+$/.test(endpoint);}catch{return false;}},'authenticated broker endpoint');env.AGENT_DOCK_EVENT_PIPE=endpoint;
 terminal=pty.spawn(config.executable,args,{cwd:config.cwd,env,cols:120,rows:40,name:'xterm-256color'});vt.onData(d=>terminal.write(d));terminal.onData(d=>{output+=d;vt.write(d);});
 const exitPromise=new Promise(resolve=>terminal.onExit(event=>{exited=true;evidence.terminals.push({event,output});resolve(event);if(failed){clearInterval(control);mock.close();process.exit(1);}}));
 await until(()=>exists(config.nativeReadyFile),'official SessionStart/native source');
 await until(()=>exists(config.capturedReadyFile),'host captured current assistant');
 await until(()=>screen().includes('CLAUDE_CONPTY_LOCAL_REPLY'),'visible native assistant');
 await until(()=>inputReady(screen(),'',cursorLine(),cursorPosition(),config.cwd),'native idle input without dialog');await delay(500);if(!inputReady(screen(),'',cursorLine(),cursorPosition(),config.cwd))throw Error('Pending native idle input changed');
 evidence.actions.push({phase:'native-exit-input',expectedScreen:screen(),cursorLine:cursorLine(),cursorPosition:cursorPosition(),send:'/exit'});await save('native exit input verified');
 terminal.write('/exit');await delay(250);if(!inputReady(screen(),'/exit',cursorLine(),cursorPosition(),config.cwd))throw Error('Pending native exit command overlay');evidence.actions.push({phase:'native-exit-confirm',expectedScreen:screen(),cursorLine:cursorLine(),cursorPosition:cursorPosition(),send:'\r'});await save('native exit command verified');terminal.write('\r');await until(()=>exited,'native /exit');const event=await exitPromise;if(event.exitCode!==0)throw Error('CLI exit '+event.exitCode);
 evidence.sourceUnchangedAfterRun=await hash(config.installedSource)===evidence.sourceSha256;if(!evidence.sourceUnchangedAfterRun)throw Error('Installed source changed');await save('');clearInterval(control);mock.close();process.exit(0);
}catch(error){failed=true;await save(String(error));console.error(String(error));if(!terminal||exited){clearInterval(control);mock.close();process.exit(1);}}
