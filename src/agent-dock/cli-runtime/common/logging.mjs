import { readFileSync, writeFileSync, mkdirSync, appendFileSync } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

// 发布布局为 <程序根>/cli-runtime/common/logging.mjs，向上两级定位程序根。
const applicationRoot=fileURLToPath(new URL('../../',import.meta.url));
const ranks={debug:0,warn:1,error:2};
const events=new Set(['logging_config_invalid','request_received','request_complete','request_rejected','runner_spawn','runner_exit','runner_cancel','runner_failed','runner_cleanup_failed','bootstrap_complete','bootstrap_failed',
  'codex_hook_server_ready','codex_session_start_received','codex_session_start_memory','codex_session_start_returned','catalog_issue',
  'agent_probe_stage_start','agent_probe_stage_complete','catalog_linked_metadata','antigravity_mcp_env_missing','antigravity_mcp_args_invalid']);
const operations=new Set(['probe','list-sessions','prepare-new','prepare-resume','installation-plan','cleanup-plan','prepare','plan','install','cleanup']);
const clients=new Set(['dsh','opencode','codex','claude-code','antigravity']);
const hookResults=new Set(['generated','no-context','empty','rejected','unavailable','invalid','timeout','pipe-unavailable','returned']);
const probePhases=new Set(['resolve-entry','version','help','resume-help','capabilities']);
const entrySources=new Set(['configured','path']);
const metadataLocations=new Set(['title-index','sessions-root','sessions-entry']);
const syscalls=new Set(['unlink','rmdir','lstat','stat','open','read','write','rename','mkdir','realpath','spawn']);
const timeoutStages=new Set(['probe','realpath','sqlite-read']);
const codes=new Set(['InvalidConfig','UnsupportedMetadataSchema','ReadOnlyMetadataUnavailable','MetadataMissing','ClientNotFound','UnsupportedClientEntry','UnsupportedVersion','UnsupportedCapability','ProbeFailed','Timeout','MissingHostIntegration','InvalidNativeSessionId','InvalidProjectPath','RuntimeResourceMissing','OwnedResourceInvalid','SourceRevisionMismatch','InvalidCursor','Cancelled','OutputLimitExceeded','AdapterFailed','UnsupportedClient','InvalidAdapterResponse','InputLimitExceeded','InvalidUtf8','InvalidRequest','InstallerFailed','BootstrapFailed']);
for(const code of ['LinkedMetadata','MetadataLimit','InvalidIndex','InvalidMetadata','UnsupportedSource','ReadFailed','ERR_ENCODING_INVALID_ENCODED_DATA','EACCES','EPERM','ENOENT','ENOTDIR','EBUSY','EIO'])codes.add(code);

/** 创建同步、失败隔离的进程日志器。
 * Args: root 为可信测试隔离目录，now 为测试时钟，diagnostic 为诊断接收器。
 * Returns: debug、warn、error 三个记录函数。Raises: 无。
 */
export function createLogger({root=applicationRoot,now=()=>new Date(),diagnostic=line=>process.stderr.write(line)}={}) {
  let level='debug',reported=false,invalid=false;
  const diagnose=()=>{if(reported)return;reported=true;try{diagnostic('AgentDock logging unavailable.\n');}catch{}};
  try {
    const configPath=path.join(root,'config.ini');
    try{writeFileSync(configPath,'[logging]\nlevel=debug\n',{flag:'wx'});}catch(error){if(error.code!=='EEXIST')throw error;}
    let section='';
    for(const raw of readFileSync(configPath,'utf8').replace(/^\uFEFF/,'').split(/\r?\n/)) {
      const line=raw.trim();if(!line || /^[;#]/.test(line))continue;
      const header=line.match(/^\[\s*([^\]]+?)\s*\]$/);
      if(header){section=header[1].toLowerCase();continue;}
      if(section!=='logging')continue;
      const entry=line.match(/^level\s*=\s*(.*?)\s*$/i);
      if(entry){const candidate=entry[1].toLowerCase();invalid=!Object.hasOwn(ranks,candidate);level=invalid?'debug':candidate;}
    }
  }catch{diagnose();}
  /** 记录固定事件与白名单字段，开场记忆保留实际返回的完整上下文。
   * Args: severity 为级别，event 为固定事件，fields 为候选元信息。
   * Returns: 无。Raises: 无。
   */
  function write(severity,event,fields={}) {
    if(ranks[severity]<ranks[level] || !events.has(event))return;
    try {
      const safe={};
      if(operations.has(fields.operation))safe.operation=fields.operation;
      if(clients.has(fields.clientKind))safe.clientKind=fields.clientKind;
      if(typeof fields.requestId==='string')safe.requestId=fields.requestId.replace(/[^a-zA-Z0-9_.:-]/g,'_').slice(0,128);
      if(typeof fields.code==='string')safe.code=codes.has(fields.code)?fields.code:'UnknownError';
      if(hookResults.has(fields.result))safe.result=fields.result;
      if(probePhases.has(fields.phase))safe.phase=fields.phase;
      if(entrySources.has(fields.entrySource))safe.entrySource=fields.entrySource;
      if(metadataLocations.has(fields.metadataLocation))safe.metadataLocation=fields.metadataLocation;
      if(typeof fields.cause==='string' && /^[A-Z0-9_]{1,32}$/.test(fields.cause))safe.cause=fields.cause;
      if(syscalls.has(fields.syscall))safe.syscall=fields.syscall;
      if(timeoutStages.has(fields.stage))safe.stage=fields.stage;
      if(typeof fields.version==='string' && /^\d{1,8}\.\d{1,8}\.\d{1,8}(?:[-+][A-Za-z0-9.-]{1,24})?$/.test(fields.version))safe.version=fields.version;
      for(const key of ['durationMs','timeoutMs','exitCode','childPid','contextBytes','noteCount','issueCount','sessionCount'])if(Number.isSafeInteger(fields[key]))safe[key]=fields[key];
      for(const key of ['hasPersonalSummary','hasProjectSummary','newSession','resumeExact','listSessions','complete','hasNextPage','cached'])if(typeof fields[key]==='boolean')safe[key]=fields[key];
      if(typeof fields.ok==='boolean')safe.ok=fields.ok;
      if(severity==='debug' && event==='codex_session_start_memory' && fields.result==='generated' &&
         typeof fields.memoryContext==='string')safe.memoryContext=fields.memoryContext;
      const date=now();
      const line=`${date.toISOString()} [${severity}] pid=${process.pid} [cli-runtime] ${event} ${JSON.stringify(safe)}\n`;
      const directory=path.join(root,'logs');mkdirSync(directory,{recursive:true});
      appendFileSync(path.join(directory,'agent-dock.log'),line,'utf8');
    }catch{diagnose();}
  }
  const logger=Object.fromEntries(Object.keys(ranks).map(severity=>[severity,(event,fields)=>write(severity,event,fields)]));
  if(invalid)logger.warn('logging_config_invalid');
  return logger;
}
let instance;
export function initializeLogging(){instance??=createLogger();}
export const logger=Object.fromEntries(Object.keys(ranks).map(level=>[level,(event,fields)=>(instance??=createLogger())[level](event,fields)]));
