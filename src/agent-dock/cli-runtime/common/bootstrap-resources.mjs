import * as fs from 'node:fs/promises';
import path from 'node:path';
import { createHash } from 'node:crypto';
import { directory, readFile } from './resources.mjs';
import { rejectDuplicateKeys } from './strict-json.mjs';
const name = 'bootstrap-plan.json', manifest = 'bootstrap-manifest.json', receipt = 'bootstrap-consumed.json';
const canonical = value => JSON.stringify(value, (_, item) => item && typeof item === 'object' && !Array.isArray(item) ? Object.fromEntries(Object.keys(item).sort().map(k => [k,item[k]])) : item);
const hash = value => createHash('sha256').update(value).digest('hex');
const fail = () => { throw Object.assign(new Error('BootstrapResourceInvalid'),{code:'BootstrapResourceInvalid'}); };
function validate(request) {
  const o = request.owner;
  if (!path.isAbsolute(request.root) || !o || Object.keys(o).sort().join(',') !== 'bootstrapId,generation,kind,ownerWindowId,sourceOperationId,workspaceId' ||
      !['bootstrapId','kind','sourceOperationId','workspaceId'].every(k => typeof o[k] === 'string' && o[k].length && !o[k].includes('\0')) ||
      !Number.isSafeInteger(o.generation) || o.generation < 1 || !Number.isSafeInteger(o.ownerWindowId) || o.ownerWindowId < 1 || !/^[a-f0-9]{64}$/.test(request.installationPlanId)) fail();
}
function parse(text) { rejectDuplicateKeys(text); return JSON.parse(text); }
function body(request) {return {version:1,owner:request.owner,installationPlanId:request.installationPlanId,...(request.execution?{execution:request.execution}:{})};}
async function read(request) {
  validate(request);
  const root = await directory(request.root);
  const text = await readFile(root,name), plan = parse(text), m = parse(await readFile(root,manifest));
  if (canonical(plan) !== canonical(body(request)) || m.root !== root || m.sha256 !== hash(text) || m.version !== 1) fail();
  return {root,plan};
}
/** 创建独立维护归属文件。Args: request 为宿主已保护的目录、维护拥有者与策略 hash。Returns: 无。Raises: 路径或归属错误。
 */
export async function createBootstrapPlan(request) {
  validate(request);
  await directory(path.dirname(request.root));
  await fs.mkdir(request.root,{mode:0o700}).catch(error => {if(error.code !== 'EEXIST')throw error;});
  const root = await directory(request.root);
  if ((await fs.readdir(root)).length) fail();
  const text = canonical(body(request));
  await fs.writeFile(path.join(root,name),text,{flag:'wx',mode:0o600});
  await fs.writeFile(path.join(root,manifest),JSON.stringify({version:1,root,sha256:hash(text)}),{flag:'wx',mode:0o600});
}
/** 原子领取维护计划一次。Args: request 为完整固定归属。Returns: 已核验计划。Raises: 重放或篡改错误。
 */
export async function consumeBootstrapPlan(request) {
  const {root,plan} = await read(request);
  await fs.writeFile(path.join(root,receipt),canonical(plan),{flag:'wx',mode:0o600});
  return (await read(request)).plan;
}
/** 全量验证后清理自有资源。Args: request 为完整固定归属。Returns: 无。Raises: 归属或文件错误。
 */
export async function cleanupBootstrapPlan(request) {
  const {root,plan} = await read(request);
  const extras=[];
  for(const file of ['bootstrap-request.json','bootstrap-result.json','bootstrap-result.tmp']) {
    try {
      const value=parse(await readFile(root,file));
      if(canonical(value.owner)!==canonical(plan.owner) || value.installationPlanId!==plan.installationPlanId)fail();
      if(file==='bootstrap-request.json' && canonical(value.execution)!==canonical(plan.execution))fail();
      extras.push(file);
    } catch(error) {if(error.code!=='ENOENT')throw error;}
  }
  let consumed = false;
  try { if(await readFile(root,receipt) !== canonical(plan))fail(); consumed = true; } catch(error) {if(error.code !== 'ENOENT')throw error;}
  for(const file of [...extras,name,manifest,...(consumed?[receipt]:[])]) await fs.unlink(path.join(root,file));
  await fs.rmdir(root).catch(error => {if(error.code !== 'ENOTEMPTY')throw error;});
}
