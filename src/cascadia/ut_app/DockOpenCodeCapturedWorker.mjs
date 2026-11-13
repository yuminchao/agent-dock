import {spawnSync} from 'node:child_process';
import {createRequire} from 'node:module';
import {createHash,randomUUID} from 'node:crypto';
import http from 'node:http';
import {mkdirSync,writeFileSync,copyFileSync,readFileSync,readdirSync} from 'node:fs';
import path from 'node:path';
import {pathToFileURL} from 'node:url';

const FIXED_EXE_SHA256='633ed71824bca9e2f1033cf6b4c477ccd660d079e33023206b9baeb36f679d91';
const digest=file=>createHash('sha256').update(readFileSync(file)).digest('hex');
const delay=ms=>new Promise(resolve=>setTimeout(resolve,ms));

/** 创建仅保留系统启动变量的独立子进程环境。
 * Args: root: 临时根目录；parent: 父环境。
 * Returns: Windows、XDG 与 npm 路径均隔离的环境。Raises: 文件写入失败。
 */
export function createIsolatedEnvironment(root,parent) {
 const env={};
 for(const [key,value] of Object.entries(parent)) if(/^(PATH|SYSTEMROOT|WINDIR|COMSPEC|PATHEXT)$/i.test(key)) env[key]=value;
 for(const name of ['home','appdata','localappdata','config','data','cache','state','work','npm','npm-cache','temp']) mkdirSync(path.join(root,name),{recursive:true});
 Object.assign(env,{
  HOME:path.join(root,'home'),USERPROFILE:path.join(root,'home'),APPDATA:path.join(root,'appdata'),LOCALAPPDATA:path.join(root,'localappdata'),
  TEMP:path.join(root,'temp'),TMP:path.join(root,'temp'),
  XDG_CONFIG_HOME:path.join(root,'config'),XDG_DATA_HOME:path.join(root,'data'),XDG_CACHE_HOME:path.join(root,'cache'),XDG_STATE_HOME:path.join(root,'state'),
  npm_config_prefix:path.join(root,'npm'),npm_config_cache:path.join(root,'npm-cache'),npm_config_globalconfig:path.join(root,'npm','npmrc'),npm_config_userconfig:path.join(root,'home','.npmrc'),
  npm_config_update_notifier:'false',npm_config_audit:'false',npm_config_fund:'false',npm_config_offline:'true',npm_config_registry:'http://127.0.0.1:9/',
  OPENCODE_DISABLE_AUTOUPDATE:'true',OPENCODE_DISABLE_PROJECT_CONFIG:'true',OPENCODE_DISABLE_DEFAULT_PLUGINS:'true',OPENCODE_DISABLE_MODELS_FETCH:'true',
 });
 for(const file of [env.npm_config_globalconfig,env.npm_config_userconfig,path.join(root,'work','.npmrc')]) writeFileSync(file,'');
 return env;
}

/** 递归记录安装文件哈希，不跟随符号链接。
 * Args: roots: 安装根目录。Returns: 绝对路径到 SHA256 的映射。Raises: 读取失败或遇到链接。
 */
export function snapshotInstallation(roots) {
 const result={};
 function visit(dir) {
  for(const item of readdirSync(dir,{withFileTypes:true}).sort((a,b)=>a.name.localeCompare(b.name))) {
   const file=path.join(dir,item.name);
   if(item.isSymbolicLink()) throw Error('InstallationSymlink: '+file);
   if(item.isDirectory()) visit(file);else if(item.isFile()) result[file]=digest(file);
  }
 }
 for(const root of roots) visit(root);
 return result;
}

/** 读取 VT 活动缓冲区当前视口，不读取历史输出。
 * Args: terminal: xterm headless 实例。Returns: 可见文本。Raises: 无。
 */
export function visibleScreen(terminal) {
 const buffer=terminal.buffer.active;
 return Array.from({length:terminal.rows},(_,row)=>buffer.getLine(buffer.viewportY+row)?.translateToString(true)??'').join('\n');
}

/** 屏幕只观察，检测风险弹窗并停止；任何屏幕均不授权键盘输入。
 * Args: screen: VT 当前可见文本。Returns: abort 或 wait。Raises: 无。
 */
export function decideScreen(screen) {
 if(/update\s+available|upgrade|permission|allow once|allow always|confirm|trust|sign\s*in|authorize|dialog/i.test(screen)) return 'abort';
 return 'wait';
}

/** 仅新建会话通过官方启动参数提交初始提示。
 * Args: native: 恢复会话 ID；prompt: 唯一测试提示。Returns: 启动参数。Raises: 无。
 */
export function launchArguments(native,prompt) {
 return native?['--session',native]:['--prompt',prompt];
}

/** 核对唯一模型请求及正式 SDK 完成消息，恢复时还必须匹配会话 ID。
 * Args: frames: 本轮帧；requests: loopback 请求；prompt: 唯一提示；native: 恢复 ID。
 * Returns: 证据是否完整。Raises: 无。
 */
export function hasCompletionEvidence(frames,requests,prompt,native) {
 const providerObserved=requests.some(request=>request.messages?.some(message=>message.role==='user'&&JSON.stringify(message.content).includes(prompt)));
 return providerObserved&&frames.some(frame=>frame.event.message?.info?.role==='user'&&frame.event.message.parts.some(part=>part.text?.includes(prompt)))&&frames.some(frame=>{
  const message=frame.event.message;
  return message?.info?.role==='assistant'&&message.info.time?.completed&&(!native||message.info.sessionID===native)&&message.parts.some(part=>part.text?.includes('LOCAL_TUI_OK'));
 });
}

/** 分别核实精确 SDK 元数据打开和运行中的原生会话视图。
 * Args: frames: 本轮帧；native: 恢复 ID；directory: 隔离目录；prompt: 旧唯一提示；screen: 当前视口。
 * Returns: 精确恢复与显示是否成立，不表示产生新消息。Raises: 无。
 */
export function hasResumeEvidence(frames,native,directory,prompt,screen) {
 return screen.includes(prompt)&&screen.includes('LOCAL_TUI_OK')&&frames.some(frame=>{
  const event=frame.event,info=event?.native_event?.properties?.info;
  return frame.protocol==='agent-dock-opencode-plugin-v1'&&event.source_version==='1.17.11'&&event.request==='opening'&&event.native_event.type==='session.bound'&&info?.id===native&&info.version==='1.17.11'&&info.directory===directory;
 });
}

/** 将终止事实与可选退出码分开记录。
 * Args: pid: PTY 子 PID；executable: 固定副本；parentPid: helper PID。Returns: 生命周期状态。Raises: 无。
 */
export function createChildLifecycle(pid,executable,parentPid) {
 const state={pid,executable,parentPid,exited:false,exitCode:null,exitObservedAt:null};
 state.onExit=event=>{state.exited=true;state.exitCode=Number.isInteger(event.exitCode)?event.exitCode:null;state.exitObservedAt=new Date().toISOString();};
 return state;
}

/** 只读采样进程 PID、父 PID、路径及创建时间，不读取命令行或凭证。
 * Args: 无。Returns: 系统进程快照。Raises: 采样失败。
 */
function processSnapshot() {
 const shell=path.join(process.env.SystemRoot,'System32/WindowsPowerShell/v1.0/powershell.exe');
 const result=spawnSync(shell,['-NoProfile','-NonInteractive','-Command','Get-CimInstance Win32_Process | Select-Object ProcessId,ParentProcessId,ExecutablePath,CreationDate | ConvertTo-Json -Compress'],{encoding:'utf8',windowsHide:true,timeout:10000});
 if(result.status!==0) throw Error('OwnedProcessSnapshotFailed');
 return JSON.parse(result.stdout);
}

/** 仅从指定根 PID 沿父子关系收集快照中的子树。
 * Args: rows: 进程快照；pid: 已创建的 PTY PID。Returns: 本子树记录。Raises: 无。
 */
function ownedTree(rows,pid) {
 const ids=new Set([pid]);let changed=true;
 while(changed) {changed=false;for(const row of rows) if(ids.has(row.ParentProcessId)&&!ids.has(row.ProcessId)) {ids.add(row.ProcessId);changed=true;}}
 return rows.filter(row=>ids.has(row.ProcessId));
}

/** 在固定副本中运行本地模型 TUI 并保存前后哈希及可见屏幕证据。
 * Args: CLI 参数 repo、ptyPackage、output、headlessPackage、隔离根、端点文件、宿主观察文件、可选精确 native ID。Returns: 写入 JSON。Raises: 隔离、哈希或运行失败。
 */
async function main() {
 const [repo,ptyPackage,output,headlessPackage,rootArg,endpointFile,observerFile,nativeArg]=process.argv.slice(2);
 if(!repo||!ptyPackage||!output||!headlessPackage||!rootArg||!endpointFile||!observerFile) throw Error('Usage: captured-worker repo ptyPackage output headlessPackage isolatedRoot endpointFile observerFile [native]');
 const require=createRequire(import.meta.url);
 const pty=require(ptyPackage);const {Terminal}=require(headlessPackage);
 const installRoot=path.join(process.env.APPDATA,'npm/node_modules/opencode-ai');
 const installationBefore=snapshotInstallation([installRoot]);
 const source=path.join(installRoot,'bin/opencode.exe');
 if(digest(source)!==FIXED_EXE_SHA256) throw Error('UnexpectedCLIHash');
 const root=path.resolve(rootArg);
 mkdirSync(root,{recursive:true});
 const env=createIsolatedEnvironment(root,process.env);
 const cli=path.join(root,'opencode.exe');copyFileSync(source,cli);
 if(digest(cli)!==FIXED_EXE_SHA256) throw Error('CopiedCLIHashMismatch');
 const frames=[],requests=[],runs=[];
 const promptFile=path.join(root,'fixture-prompt.txt');
 const prompt=nativeArg?readFileSync(promptFile,'utf8'):'Reply LOCAL_TUI_OK. Fixture nonce: '+randomUUID();
 if(!nativeArg) writeFileSync(promptFile,prompt);
 let pipe;
 for(let retry=0;retry<1200;retry++) {
  try {pipe=readFileSync(endpointFile,'utf8').trim();if(pipe)break;} catch {}
  await delay(25);
 }
 if(!pipe?.startsWith('\\\\.\\pipe\\') ) throw Error('MissingNativeBrokerEndpoint');
 // 宿主写入的观察文件只供断言；插件直接连接原生端点，worker 不生成收据。
 const refreshFrames=()=>{
  try {
   const rows=JSON.parse(readFileSync(observerFile,'utf8'));
   if(!Array.isArray(rows)) throw Error('InvalidNativeObservation');
   frames.splice(0,frames.length,...rows.filter(row=>row.response?.capture_outcome==='Accepted'||row.response?.source_opened===true).map(row=>row.frame));
  } catch(error) {if(error.code!=='ENOENT'&&!(error instanceof SyntaxError))throw error;}
 };
 const server=http.createServer(async(req,res)=>{
  try {
   let body='';for await(const chunk of req)body+=chunk;
   requests.push(JSON.parse(body));res.writeHead(200,{'Content-Type':'text/event-stream'});
   for(const delta of [{role:'assistant'},{content:'LOCAL_'},{content:'TUI_OK'}]) res.write('data: '+JSON.stringify({id:'chatcmpl-local',object:'chat.completion.chunk',created:1,model:'mock',choices:[{index:0,delta,finish_reason:null}]})+'\n\n');
   res.end('data: '+JSON.stringify({id:'chatcmpl-local',object:'chat.completion.chunk',created:1,model:'mock',choices:[{index:0,delta:{},finish_reason:'stop'}]})+'\n\ndata: [DONE]\n\n');
  } catch {res.writeHead(400);res.end();}
 });
 let failure=null,version=null;
 try {
  await new Promise(resolve=>server.listen(0,'127.0.0.1',resolve));
  const config={autoupdate:false,plugin:[pathToFileURL(path.join(repo,'src/agent-dock/adapters/opencode/plugin.mjs')).href],model:'local/mock',small_model:'local/mock',enabled_providers:['local'],provider:{local:{npm:'@ai-sdk/openai-compatible',name:'Local mock',options:{baseURL:`http://127.0.0.1:${server.address().port}/v1`,apiKey:'local-fixture'},models:{mock:{name:'Mock',limit:{context:16000,output:2000}}}}}};
  Object.assign(env,{OPENCODE_CONFIG_CONTENT:JSON.stringify(config),AGENT_DOCK_EVENT_PIPE:pipe});
  version=spawnSync(cli,['--version'],{env,cwd:path.join(root,'work'),encoding:'utf8',windowsHide:true,timeout:10000});
  if(version.status!==0||version.stdout.trim()!=='1.17.11') throw Error('UnexpectedCLI');
  async function run(native) {
   const start=frames.length;let raw='',reason='timeout',parseError=null,successScreen=null,resumeObservedAt=null;
   const terminal=new Terminal({cols:120,rows:40,allowProposedApi:true});
   let parsing=Promise.resolve();
   const child=pty.spawn(cli,launchArguments(native,prompt),{env:{...env,...(native?{AGENT_DOCK_NATIVE_SESSION_ID:native}:{})},cwd:path.join(root,'work'),cols:120,rows:40,name:'xterm-256color',useConpty:true});
   const lifecycle=createChildLifecycle(child.pid,cli,process.pid);
   let ownershipError=null;
   const sample=()=>{try {return processSnapshot();}catch(error) {ownershipError=String(error);return [];}};
   const ownershipAtStart=ownedTree(sample(),child.pid);
   child.onData(data=>{raw+=data;parsing=parsing.then(()=>new Promise(resolve=>terminal.write(data,resolve))).catch(error=>{parseError=String(error);});});
   child.onExit(lifecycle.onExit);
   try {
    const deadline=Date.now()+90000;
    while(Date.now()<deadline&&!lifecycle.exited) {
     refreshFrames();
     await parsing;
     if(parseError) {reason='vt-parser-error';break;}
     const screen=visibleScreen(terminal),decision=decideScreen(screen);
     if(decision==='abort') {reason='unexpected-dialog';break;}
     if(native&&frames.slice(start).some(frame=>frame.event.message)) {reason='unexpected-resume-message';break;}
     if(native?hasResumeEvidence(frames.slice(start),native,path.join(root,'work'),prompt,screen):hasCompletionEvidence(frames.slice(start),requests,prompt)) {
      if(native&&resumeObservedAt===null)resumeObservedAt=Date.now();
      if(!native||Date.now()-resumeObservedAt>=1000){reason=native?'restored':'completed';successScreen=screen;break;}
     }
     await delay(100);
    }
    if(lifecycle.exited&&reason==='timeout') reason='early-exit';
   } finally {
    // 只停止本 helper 创建的 PTY，不向未知页面发送 /exit、Esc 或确认键。
    const ownershipBeforeStop=ownedTree(sample(),child.pid);
    if(!lifecycle.exited) {child.kill();const stopDeadline=Date.now()+10000;while(!lifecycle.exited&&Date.now()<stopDeadline) await delay(100);if(!lifecycle.exited) reason='child-stop-timeout';}
    const afterStop=sample();
    const observed=[...ownershipAtStart,...ownershipBeforeStop];
    const survivors=afterStop.filter(row=>observed.some(owned=>row.ProcessId===owned.ProcessId&&row.CreationDate===owned.CreationDate));
    const exactExecutableSurvivors=afterStop.filter(row=>row.ExecutablePath?.toLowerCase()===cli.toLowerCase());
    if(survivors.length||exactExecutableSurvivors.length) reason='owned-process-survived';
    if(ownershipError) reason='ownership-probe-failed';
    await parsing;
    runs.push({native:native??null,lifecycle,ownershipError,ownershipAtStart,ownershipBeforeStop,survivors,exactExecutableSurvivors,successScreen,promptViaArguments:!native,reason,parseError,frames:frames.slice(start),visibleScreen:visibleScreen(terminal),terminalTail:raw.slice(-20000)});
    terminal.dispose();
   }
   if(!['completed','restored'].includes(reason)) throw Error('TUIStopped: '+reason);
  }
  await run(nativeArg||undefined);
 } catch(error) {failure=String(error);}
 finally {
  server.closeAllConnections();server.close();
  let installationAfter=null,installationUnchanged=false;
  try {installationAfter=snapshotInstallation([installRoot]);installationUnchanged=JSON.stringify(installationBefore)===JSON.stringify(installationAfter);} catch(error) {failure=String(error);}
  if(!installationUnchanged) failure='GlobalInstallationChanged: '+(failure??'hash mismatch');
  writeFileSync(output,JSON.stringify({version:version?.stdout?.trim(),root,prompt,runs,requests,failure,installationBefore,installationAfter,installationUnchanged},null,2));
 }
 if(failure) throw Error(failure);
 console.log(JSON.stringify({root,runs:runs.map(run=>({native:run.native,reason:run.reason,promptViaArguments:run.promptViaArguments,frames:run.frames.length})),requests:requests.length}));
}
if(process.argv[1]&&import.meta.url===pathToFileURL(path.resolve(process.argv[1])).href) await main();
