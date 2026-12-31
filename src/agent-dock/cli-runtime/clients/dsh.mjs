import path from 'node:path';
import { stat, readFile } from 'node:fs/promises';
import { runProcess } from '../common/process.mjs';
const sha='5329bef04d71e003ce07dd978d84dc2c4ab0795b';
const fail=code=>Object.assign(new Error(code),{code});
/** 解析固定官方入口，完全拒绝 shell 解释。
 * Args: configuredPath 为入口，env 为独立环境。
 * Returns: 可信 Node 前缀与环境。
 * Raises: ClientNotFound、UnsupportedClientEntry 或 UnsupportedVersion。
 */
export async function resolveEntry(configuredPath, env=process.env) {
 if(configuredPath) return inspectEntry(configuredPath,env);
 const key=Object.keys(env).find(k=>k.toLowerCase()==='path');
 const directories=(env[key]??'').split(path.delimiter).filter(path.isAbsolute);
 const userProfile=env.USERPROFILE;
 if(userProfile && path.isAbsolute(userProfile))
  directories.push(path.join(userProfile,'.codex','deps','agent-dock-dsh-tui'));
 let code='ClientNotFound';
 for(const dir of directories){
  try{return await inspectEntry(path.join(dir,'dsh.cmd'),env);}
  catch(error){
   if(error.code==='UnsupportedVersion' || (error.code==='UnsupportedClientEntry' && code==='ClientNotFound'))code=error.code;
   else if(!['ClientNotFound','UnsupportedClientEntry','UnsupportedVersion'].includes(error.code))throw error;
  }
 }
 throw fail(code);
}

/** 检查单个固定启动器，识别 npm 入口的版本不兼容。
 * Args: entry 为启动脚本路径，env 为进程环境。
 * Returns: 原生 Node 启动参数与有效环境。
 * Raises: 入口缺失、不受支持或版本不兼容。
 */
async function inspectEntry(entry,env){
 if(!path.isAbsolute(entry)) throw fail('ClientNotFound');
 let info; try{info=await stat(entry);}catch{throw fail('ClientNotFound');}
 if(!info.isFile()||info.size>65536)throw fail('UnsupportedClientEntry');
 if(!entry.endsWith('.cmd')){
  if(path.extname(entry)===''){
   const sibling=entry+'.cmd';
   try{if((await stat(sibling)).isFile())return inspectEntry(sibling,env);}catch{}
  }
  throw fail('UnsupportedClientEntry');
 }
 const text=(await readFile(entry,'utf8')).replaceAll('\r','').trim();
 const expected=['@echo off',`rem Agent Dock: fixed official TUI ${sha}`,'setlocal','set "DSH_HOME=%~dp0home"','set "DSH_TELEMETRY_DISABLED=1"'];
 const lines=text.split('\n');
 if(lines.length!==7||expected.some((v,i)=>lines[i]!==v)||!/^"[A-Za-z]:\\[^"\r\n]+\\node.exe" /.test(lines[5])||lines[5].slice(lines[5].indexOf('" ')+2)!==`"%~dp0deepseek-harness-${sha}\\apps\\cli\\lib\\bin.js" %*`||lines[6]!=='exit /b %errorlevel%'){
  if(text.includes('"%dp0%\\node_modules\\@deepseek-ai\\dsh\\lib\\bin.js" %*')){
   const pkg=await readFile(path.join(path.dirname(entry),'node_modules/@deepseek-ai/dsh/package.json'),'utf8').then(JSON.parse).catch(()=>null);
   if(pkg?.name==='@deepseek-ai/dsh' && pkg.bin?.dsh==='lib/bin.js' && typeof pkg.version==='string' && pkg.version!=='0.0.1')throw fail('UnsupportedVersion');
  }
  throw fail('UnsupportedClientEntry');
 }
 const bin=path.join(path.dirname(entry),`deepseek-harness-${sha}`,'apps/cli/lib/bin.js');
 let pkg; try { pkg=JSON.parse(await readFile(path.join(path.dirname(bin),'../package.json'),'utf8')); if (!(await stat(bin)).isFile()) throw 0; } catch { throw fail('UnsupportedClientEntry'); }
 if(pkg.name!=='@deepseek-ai/dsh'||pkg.version!=='0.0.1')throw fail('UnsupportedClientEntry');
 return {configuredPath:entry,resolvedExecutable:process.execPath,prefix:[bin],env:{...env,DSH_HOME:path.join(path.dirname(entry),'home'),DSH_TELEMETRY_DISABLED:'1'}};
}
/** 只读运行版本与帮助，共享期限。
 * Args: request 为请求，runtime 为执行依赖。
 * Returns: 严格探测包络。
 * Raises: 取消、超时或探测错误。
 */
export async function probe(request,runtime={}) {
 const signal=request.signal??runtime.signal; if(signal?.aborted)throw fail('Cancelled');
 const end=performance.now()+5000; const e=await resolveEntry(request.client.configuredPath,runtime.env??process.env);
 async function command(arg){const timeoutMs=Math.floor(end-performance.now());if(timeoutMs<=0)throw fail('Timeout'); const r=await(runtime.runProcess??runProcess)(e.resolvedExecutable,[...e.prefix,arg],{env:e.env,cwd:request.cwd,signal,timeoutMs});if(signal?.aborted)throw fail('Cancelled');if(performance.now()>=end)throw fail('Timeout');if(r.code!==0)throw fail('ProbeFailed');return (r.stdout??'')+'\n'+(r.stderr??'');}
 const versionText=await command('--version'); const version=versionText.match(/\b0\.0\.1\b/)?.[0];if(!version)throw fail('UnsupportedVersion');
 const help=await command('--help'); const known=/--resume\s+<[^>]+>/.test(help)&&/--config/.test(help)&&/no arguments to start a session|start an interactive session/i.test(help);
 return {configuredPath:e.configuredPath,resolvedExecutable:e.resolvedExecutable,version,capabilities:{listSessions:known,newSession:known,resumeExact:known,identityEvents:false,titleEvents:false,gracefulExit:false}};
}
export async function listSessions(request,runtime={}) {const v=await probe(request,runtime);if(!v.capabilities.listSessions)throw fail('UnsupportedVersion');const e=await resolveEntry(v.configuredPath,runtime.env??process.env);const {listSessions:read}=await import('./dsh-catalog.mjs');return read(request,{...runtime,root:e.env.DSH_HOME,verifiedVersion:v.version});}


export {prepare,cleanupPlan,installationPlan} from './dsh-launch.mjs';
