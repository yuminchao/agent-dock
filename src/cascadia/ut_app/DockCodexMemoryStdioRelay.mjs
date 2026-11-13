// 仅用于隔离验收；原字节记录并转发真实 bridge 的 stdio，不生成协议响应。
import {spawn} from 'node:child_process';
import {appendFileSync,writeFileSync,readFileSync} from 'node:fs';
import {createHash} from 'node:crypto';
import path from 'node:path';
import {tmpdir} from 'node:os';
import {fileURLToPath} from 'node:url';
import {Transform} from 'node:stream';

const [bridge,logPrefix,...args]=process.argv.slice(2);
const app=path.dirname(fileURLToPath(import.meta.url));
const root=path.dirname(app);
const home=path.join(root,'home');
if(!/^codex-native-conpty-\d+$/.test(path.basename(root))||
 path.resolve(tmpdir())!==home||
 ['HOME','USERPROFILE','CODEX_HOME','APPDATA','LOCALAPPDATA','TEMP','TMP'].some(key=>!process.env[key]||path.resolve(process.env[key])!==home)||
 path.basename(app)!=='app'||!bridge||path.resolve(bridge)!==path.join(app,'agent-dock-mcp.exe')||
 !logPrefix||path.resolve(logPrefix)!==path.join(root,'memory-wire')||
 args.length!==4||args[0]!=='--pipe'||args[2]!=='--host-pid'||!/^\d+$/.test(args[3])){
 throw Error('Only the owned fixture bridge may be relayed');
}
for(const direction of ['stdin','stdout','stderr'])writeFileSync(logPrefix+'.'+direction,Buffer.alloc(0));
/** 保留字节和顺序，同时记录单个 stdio 方向。Args: direction: 固定方向。Returns: 字节透传流。Raises: 写日志错误。 */
function trace(direction){
 return new Transform({transform(chunk,encoding,done){
  try{appendFileSync(logPrefix+'.'+direction,chunk);done(null,chunk);}catch(error){done(error);}
 }});
}
const bridgeSha256=createHash('sha256').update(readFileSync(bridge)).digest('hex');
const spawnStartedAtUtc=new Date().toISOString();
const child=spawn(bridge,args,{env:process.env,cwd:app,windowsHide:true,stdio:['pipe','pipe','pipe']});
writeFileSync(logPrefix+'.process.json',JSON.stringify({relayPid:process.pid,bridgePid:child.pid,bridge,args,bridgeSha256,spawnStartedAtUtc,spawnObservedAtUtc:new Date().toISOString(),creationTimeSource:'Node spawn observation; not kernel creation time'}));
process.stdin.pipe(trace('stdin')).pipe(child.stdin);
child.stdout.pipe(trace('stdout')).pipe(process.stdout);
child.stderr.pipe(trace('stderr')).pipe(process.stderr);
// bridge 已关闭时不向 stdout 写诊断，也不构造补偿协议帧。
child.stdin.on('error',error=>{if(error.code!=='EPIPE')process.stderr.write(String(error)+'\n');});
child.on('error',error=>{process.stderr.write(String(error)+'\n');process.exitCode=1;});
child.on('close',(code,signal)=>{process.stdin.unpipe();process.stdin.pause();process.exitCode=code??1;if(signal)process.stderr.write('Bridge signal: '+signal+'\n');});
