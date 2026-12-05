import path from 'node:path';
import {pathToFileURL} from 'node:url';
import {stat,realpath} from 'node:fs/promises';
import {createHash} from 'node:crypto';
import {probe,resolveEntry} from './dsh.mjs';
import {runProcess} from '../common/process.mjs';
import {createOwnedPlan,cleanupOwnedPlan, memoryBridgeArgs } from '../common/resources.mjs';
import {nativeProjectPath,applicationRootFromModule} from './opencode-launch.mjs';
const fail=code=>{throw Object.assign(Error(code),{code});};
const pipe=v=>typeof v==='string'&&/^\\\\\.\\pipe\\agent-dock-[^\\\r\n\0]+$/.test(v);
/** 在启动前合并个人配置并登记最终 YAML。
 * Args: request 为归属请求，runtime 为可信依赖。
 * Returns: 私有启动计划标识。
 * Raises: 验证、配置合并或资源错误。
 */
export async function prepare(request,runtime={}) {
 const v=await(runtime.probe??probe)(request,runtime), resume=request.operation==='prepare-resume';
 if(v.version!=='0.0.1'||!v.capabilities[resume?'resumeExact':'newSession'])fail('UnsupportedVersion');
 const id=request.session.nativeSessionId;
 if(resume?!/^(?:main-)?session-[A-Za-z0-9][A-Za-z0-9_-]{0,480}$/.test(id??''):id!==undefined)fail('InvalidNativeSessionId');
 const h=request.hostIntegration;
 if(!h||!pipe(h.eventPipe)||!Number.isInteger(h.hostPid)||h.hostPid<1||h.hostPid>4294967295||(h.memoryPipe!==undefined&&!pipe(h.memoryPipe)))fail('MissingHostIntegration');
 let cwd;try{cwd=await realpath(nativeProjectPath(request.scope.projectPath));if(!(await stat(cwd)).isDirectory())throw 0;}catch{fail('InvalidProjectPath');}
 const e=await(runtime.resolveEntry??resolveEntry)(request.client.configuredPath,runtime.env??process.env);
 if (resume) {
  const {scan}=await import('../../adapters/dsh/session-catalog.mjs');
  const {entries}=await scan(e.env.DSH_HOME,cwd,{signal:request.signal??runtime.signal});
  if (!entries.some(entry=>entry.nativeId===id)) fail('NativeSessionNotFound');
 }
 const root=runtime.applicationRoot??applicationRootFromModule(import.meta.url), helper=path.join(root,'adapters/dsh/runtime-merge.mjs'),source=path.join(root,'adapters/dsh/source-plugin.mjs'),bridge=path.join(root,'agent-dock-mcp.exe');
 for(const f of [e.resolvedExecutable,helper,source,...(h.memoryPipe?[bridge]:[])])try{if(!path.isAbsolute(f)||!(await stat(f)).isFile())throw 0;}catch{fail('RuntimeResourceMissing');}
 const own=[{insert:[{id:'agent-dock-dsh-source',name:pathToFileURL(source).href,config:{opening:true}}]}];
 if(h.memoryPipe)own.push({insert:[{id:'agent-dock-memory',name:'@deepseek-ai/dsh-mcp-client',config:{command:bridge,args:memoryBridgeArgs(request),serverName:'agent_dock_memory',transport:'stdio',failOnStartupError:false}}]});
 let merged;try{const r=await(runtime.runProcess??runProcess)(e.resolvedExecutable,[helper,'--agent-dock-prepare',e.prefix[0]],{cwd,env:e.env,input:JSON.stringify(own),timeoutMs:5000,maxBytes:1048576,signal:request.signal??runtime.signal});if(r.code!==0||!r.stdout?.trim())throw 0;merged=r.stdout;}catch(error){if(['Cancelled','Timeout'].includes(error.code))throw error;fail('InvalidConfig');}
 const changes={DSH_HOME:e.env.DSH_HOME,DSH_TELEMETRY_DISABLED:e.env.DSH_TELEMETRY_DISABLED,AGENT_DOCK_EVENT_PIPE:h.eventPipe};if(resume)changes.AGENT_DOCK_NATIVE_SESSION_ID=id;
 const launch={configuredPath:e.configuredPath,resolvedExecutable:e.resolvedExecutable,version:v.version,argv:[...e.prefix,'--config',path.join(request.privateResourceDirectory,'config.yaml'),...(resume?['--resume',id]:[])],cwd,mode:resume?'resume':'new',allowedEnvironmentChanges:changes,allowedEnvironmentRemovals:!resume&&Object.hasOwn(runtime.env??process.env,'AGENT_DOCK_NATIVE_SESSION_ID')?['AGENT_DOCK_NATIVE_SESSION_ID']:[],...(resume?{expectedNativeSessionId:id}:{})};
 const {launchPlanId}=await createOwnedPlan(request,launch,{'config.yaml':merged});return {launchPlanId,configuredPath:launch.configuredPath,resolvedExecutable:launch.resolvedExecutable,version:v.version};
}
export const cleanupPlan=cleanupOwnedPlan;
export function installationPlan(){const strategy={title:'安装固定 dsh TUI 0.0.1',officialSource:'https://github.com/deepseek-ai/deepseek-harness/tree/5329bef04d71e003ce07dd978d84dc2c4ab0795b',scope:'user',prerequisites:['Node.js','固定官方源码 5329bef04d71e003ce07dd978d84dc2c4ab0795b'],steps:[{tool:'manual',argv:[],description:'遵循固定提交的官方 README，在用户目录构建 TUI 并配置受支持的固定 launcher。'}]};return {launchPlanId:createHash('sha256').update(JSON.stringify(strategy)).digest('hex'),strategy};}

