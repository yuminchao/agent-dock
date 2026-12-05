import path from 'node:path';
import { validateLaunchPlan } from './common/launch-plan.mjs';
import { rejectDuplicateKeys } from './common/strict-json.mjs';
try{
  if(process.argv.length!==2)throw new Error();
  const chunks=[];let size=0;for await(const chunk of process.stdin){size+=chunk.length;if(size>1024*1024)throw new Error();chunks.push(chunk);}
  const text=new TextDecoder('utf-8',{fatal:true}).decode(Buffer.concat(chunks));const request=JSON.parse(text);rejectDuplicateKeys(text);
  const {plan}=await validateLaunchPlan(path.join(request.privateResourceDirectory,'launch-plan.json'),request.launchPlanId,request);
  if(typeof plan.version!=='string'||!plan.version.length||Buffer.byteLength(plan.version)>32768||plan.version.includes('\0'))throw new Error();
  const output=JSON.stringify({version:plan.version,launchPlanId:plan.launchPlanId,mode:plan.mode,expectedNativeSessionId:plan.expectedNativeSessionId,nativeIdentityOrigin:plan.nativeIdentityOrigin,operationId:plan.operationId,scope:plan.scope,session:plan.session,instance:plan.instance});
  if(Buffer.byteLength(output)>1024*1024)throw new Error();process.stdout.write(output+'\n');
}catch{process.stderr.write('Plan inspection failed.\n');process.exitCode=1;}
