import fs from 'node:fs/promises';
import path from 'node:path';
import { readOwnedPlan } from './resources.mjs';
import { rejectDuplicateKeys } from './strict-json.mjs';
const LIMIT=1024*1024;
const invalid=()=>{throw new Error('Invalid launch plan');};
const record=value=>value!==null && typeof value==='object' && !Array.isArray(value);
const string=value=>typeof value==='string' && !value.includes('\0');
/** 有界读取普通元数据文件，拒绝链接和重复 JSON 字段。
 * Args: target 为文件绝对路径。
 * Returns: 已解析元数据。
 * Raises: 文件、编码或数据验证错误。
 */
async function metadata(target){
  const stat=await fs.lstat(target);if(!stat.isFile()||stat.isSymbolicLink()||stat.size>LIMIT)invalid();
  const handle=await fs.open(target,'r');
  try{const after=await handle.stat();if(after.ino!==stat.ino||after.dev!==stat.dev)invalid();const buffer=Buffer.alloc(LIMIT+1);let length=0;while(length<buffer.length){const part=await handle.read(buffer,length,buffer.length-length,null);if(!part.bytesRead)break;length+=part.bytesRead;}if(length>LIMIT)invalid();const text=new TextDecoder('utf-8',{fatal:true}).decode(buffer.subarray(0,length));const parsed=JSON.parse(text);rejectDuplicateKeys(text);return parsed;}finally{await handle.close();}
}
/** 验证执行参数和磁盘归属，返回供执行或宿主读取的计划。
 * Args: planPath 为固定计划路径，id 为已登记计划 ID，request 为可选完整登记请求。
 * Returns: 完整归属请求与核验计划。
 * Raises: 不可信路径、身份或启动参数错误。
 */
export async function validateLaunchPlan(planPath,id,request){
  if(!string(planPath)||!path.isAbsolute(planPath)||path.basename(planPath)!=='launch-plan.json'||!string(id)||!/^[a-f0-9]{64}$/.test(id))invalid();
  const root=path.dirname(planPath);const manifest=await metadata(path.join(root,'owned-resources.json'));const raw=await metadata(planPath);
  if(manifest.launchPlanId!==id||raw.launchPlanId!==id||!['new','resume'].includes(raw.mode))invalid();
  const query=request??{operation:raw.mode==='new'?'prepare-new':'prepare-resume',requestId:manifest.owner?.operationId,client:manifest.owner?.client,scope:manifest.owner?.scope,session:manifest.owner?.session,instance:manifest.owner?.instance,privateResourceDirectory:root,launchPlanId:id};
  if(query.launchPlanId!==id||path.resolve(query.privateResourceDirectory)!==path.resolve(root)||query.operation!==(raw.mode==='new'?'prepare-new':'prepare-resume'))invalid();
  const plan=await readOwnedPlan(query);
  if(!string(plan.resolvedExecutable)||!path.isAbsolute(plan.resolvedExecutable)||!Array.isArray(plan.argv)||plan.argv.some(v=>!string(v))||!string(plan.cwd)||!path.isAbsolute(plan.cwd)||!record(plan.allowedEnvironmentChanges))invalid();
  const executable=await fs.lstat(plan.resolvedExecutable);if(!executable.isFile()||executable.isSymbolicLink()||!(await fs.stat(plan.cwd)).isDirectory())invalid();
  if(Object.entries(plan.allowedEnvironmentChanges).some(([key,value])=>!/^[_a-zA-Z][_a-zA-Z0-9]*$/.test(key)||!string(value)))invalid();
  const environmentKeys=Object.keys(plan.allowedEnvironmentChanges).map(key=>key.toUpperCase());
  if(new Set(environmentKeys).size!==environmentKeys.length||(plan.allowedEnvironmentRemovals??[]).some(key=>environmentKeys.includes(key.toUpperCase())))invalid();
  if(plan.operationId!==query.requestId)invalid();
  return {plan,request:query};
}
/** 从环境副本删除全部大小写别名后应用明确变更。
 * Args: plan 为已验证启动计划，source 为原始环境。
 * Returns: 独立环境对象。
 * Raises: 无。
 */
export function launchEnvironment(plan,source=process.env){
  const env={...source};
  for(const key of [...(plan.allowedEnvironmentRemovals??[]),...Object.keys(plan.allowedEnvironmentChanges)])for(const existing of Object.keys(env))if(existing.toUpperCase()===key.toUpperCase())delete env[existing];
  return Object.assign(env,plan.allowedEnvironmentChanges);
}
