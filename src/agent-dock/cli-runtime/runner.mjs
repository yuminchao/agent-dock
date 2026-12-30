import { spawn } from 'node:child_process';
import { constants } from 'node:os';
import { validateLaunchPlan, launchEnvironment } from './common/launch-plan.mjs';
import { consumeOwnedPlan, cleanupOwnedPlan } from './common/resources.mjs';
import { logger, initializeLogging } from './common/logging.mjs';
initializeLogging();
const diagnostic=()=>process.stderr.write('Runner launch validation failed.\n');
let child,request,consumed=false,timer,closingSignal,exitSignal;
/** 转发关闭信号并设置有界强制结束。
 * Args: signal 为进程关闭信号。
 * Returns: 无。
 * Raises: 无。
 */
function close(signal){logger.debug('runner_cancel');closingSignal??=signal;if(child){child.kill(signal);timer??=setTimeout(()=>child.kill('SIGKILL'),1500);timer.unref();}}
try{
  const args=process.argv.slice(2);if(args.length!==4||args[0]!=='--plan'||args[2]!=='--id')throw new Error();
  const verified=await validateLaunchPlan(args[1],args[3]);request=verified.request;const plan=verified.plan;
  await consumeOwnedPlan(request);consumed=true;
  for(const signal of ['SIGINT','SIGTERM','SIGHUP'])process.on(signal,()=>close(signal));
  const outcome=await new Promise(resolve=>{
    child=spawn(plan.resolvedExecutable,plan.argv,{cwd:plan.cwd,env:launchEnvironment(plan),stdio:'inherit',shell:false,windowsHide:true});
    logger.debug('runner_spawn',{childPid:child.pid});
    child.once('error',()=>{diagnostic();resolve({code:1});});child.once('close',(code,signal)=>resolve({code,signal}));
  });
  clearTimeout(timer);
  logger[outcome.code===0?'debug':'warn']('runner_exit',{exitCode:outcome.code});
  process.exitCode=outcome.code??128+(constants.signals[outcome.signal??closingSignal]??1);
  exitSignal=outcome.signal;
}catch{logger.error('runner_failed');diagnostic();process.exitCode=1;}
finally{if(consumed)try{await cleanupOwnedPlan(request);}catch{logger.warn('runner_cleanup_failed');process.stderr.write('Runner resource cleanup failed.\n');}}

if(exitSignal&&process.platform!=='win32'){process.removeAllListeners(exitSignal);process.kill(process.pid,exitSignal);}
