import fs from 'node:fs/promises';
import { createOwnedPlan, cleanupOwnedPlan } from './common/resources.mjs';

// 隔离实际 Page 的协议夹具；只创建空闲 Node 子进程，不调用模型。
// Args: stdin 为正式 runtime 请求。Returns: 正式协议响应。Raises: 无效夹具请求。
const chunks = [];
for await (const chunk of process.stdin) chunks.push(chunk);
const request = JSON.parse(Buffer.concat(chunks).toString('utf8'));
await fs.appendFile(new URL('../request-count.log', import.meta.url), request.operation + '\n');
const envelope = {protocolVersion: 1, requestId: request.requestId, operation: request.operation, scope: request.scope};
if (request.instance) Object.assign(envelope, {instance: request.instance, session: request.session});
let result;
if (request.operation.startsWith('prepare-')) {
  const plan = await createOwnedPlan(request, {
    configuredPath: request.client.configuredPath, resolvedExecutable: process.execPath,
    version: 'fixture', argv: ['-e', 'process.stdout.write("SERVICE_READY\\n");setInterval(()=>{},1000)'],
    cwd: request.scope.projectPath, mode: request.operation === 'prepare-resume' ? 'resume' : 'new',
    ...(request.session.nativeSessionId ? {expectedNativeSessionId: request.session.nativeSessionId} : {}),
    allowedEnvironmentChanges: {}
  });
  await fs.appendFile(new URL('../prepare-count.log', import.meta.url), request.operation + '\n');
  result = {launchPlanId: plan.launchPlanId, configuredPath: request.client.configuredPath, resolvedExecutable: process.execPath, version: 'fixture'};
} else if (request.operation === 'probe') {
  try { result = await (await import('./clients/opencode.mjs')).probe(request); }
  catch (error) {
    process.stdout.write(JSON.stringify({...envelope, ok:false, error:{code:error.code ?? 'ProbeFailed', stage:request.operation, message:'fixture probe failed', retryable:false}}));
    process.exit(0);
  }
} else if (request.operation === 'list-sessions') {
  const entries = request.client.kind === 'codex' ? ['native-source','native-target'].map((nativeId,index) => ({nativeId,title:index ? '目标会话' : '来源会话',projectPath:request.scope.projectPath,isSubagent:false})) : [];
  result = {entries, complete:true, sourceRevision:'page-fixture', errors:[]};
} else if (request.operation === 'cleanup-plan') {
  await cleanupOwnedPlan(request); result = {};
} else {
  throw new Error('Unexpected fixture operation: ' + request.operation);
}
process.stdout.write(JSON.stringify({...envelope, ok: true, result}));
