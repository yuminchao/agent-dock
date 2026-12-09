import * as antigravity from './clients/antigravity.mjs';
import * as dsh from './clients/dsh.mjs';
import * as opencode from './clients/opencode.mjs';
import * as claude from './clients/claude-code.mjs';
import * as codex from './clients/codex.mjs';
import { pathToFileURL } from 'node:url';
import { MAX_PROTOCOL_BYTES, parseRequest, validateResponse } from './protocol.mjs';
import { logger, initializeLogging } from './common/logging.mjs';

const operations = { probe: 'probe', 'list-sessions': 'listSessions', 'rename-session': 'renameSession', 'prepare-new': 'prepare', 'prepare-resume': 'prepare', 'installation-plan': 'installationPlan', 'cleanup-plan': 'cleanupPlan' };
/** 包装客户端 payload，并保留稳定错误码。
 * Args: adapter 为可信实现，runtime 为可信依赖。
 * Returns: 协议处理函数。
 */
export function createClientHandler(adapter, runtime = {}) {
 return async request => {
  const envelope = { protocolVersion: 1, requestId: request.requestId, operation: request.operation, scope: request.scope };
  if (request.instance) Object.assign(envelope, { instance: request.instance, session: request.session });
  try { return { ...envelope, ok: true, result: await adapter[operations[request.operation]](request, runtime) }; }
  catch (error) {
    if (!adapter[operations[request.operation]])
      return { ...envelope, ok: false, error: { code: 'UnsupportedCapability', stage: request.operation, message: 'UnsupportedCapability', retryable: false } };
    const known = ['InvalidConfig', 'UnsupportedMetadataSchema', 'ReadOnlyMetadataUnavailable', 'MetadataMissing', 'LinkedMetadata', 'MetadataLimit', 'ReadFailed', 'ClientNotFound', 'UnsupportedClientEntry', 'UnsupportedVersion', 'UnsupportedCapability', 'ProbeFailed', 'Timeout', 'MissingHostIntegration', 'InvalidNativeSessionId', 'InvalidProjectPath', 'RuntimeResourceMissing', 'OwnedResourceInvalid', 'SourceRevisionMismatch', 'InvalidCursor', 'Cancelled', 'OutputLimitExceeded'];
    const code = known.includes(error.code) || ['InvalidSessionTitle', 'SessionRenameFailed', 'NativeSessionNotFound'].includes(error.code) ? error.code : 'AdapterFailed';
    if (code === 'AdapterFailed') {
      logger.warn('catalog_issue', {
        operation: request.operation,
        clientKind: request.client?.kind,
        requestId: request.requestId,
        code,
        cause: typeof error?.code === 'string' ? error.code : undefined,
        syscall: typeof error?.syscall === 'string' ? error.syscall : undefined,
      });
    }
    return { ...envelope, ok: false, error: { code, stage: request.operation.startsWith('prepare') ? 'prepare' : request.operation, message: code, retryable: false } };
  }
};
}
export const defaultAdapters = { antigravity: createClientHandler(antigravity), dsh: createClientHandler(dsh), opencode: createClientHandler(opencode), codex: createClientHandler(codex), 'claude-code': createClientHandler(claude) };

/** 将有效请求交给显式注入的客户端适配器。
 * Args: request 为已校验请求，adapters 为按客户端类型索引的处理函数。
 * Returns: 单条已校验协议响应。
 */
export async function dispatch(request, adapters = defaultAdapters) {
  const envelope = { protocolVersion: 1, requestId: request.requestId, operation: request.operation, scope: request.scope };
  if (request.instance) Object.assign(envelope, { instance: request.instance, session: request.session });
  const error = code => ({ ...envelope, ok: false, error: { code, stage: 'driver', message: code, retryable: false } });
  if (!Object.hasOwn(adapters, request.client.kind)) return error('UnsupportedClient');
  try {
    const reply = await adapters[request.client.kind](request);
    return validateResponse(reply, request).ok ? reply : error('InvalidAdapterResponse');
  } catch { return error('AdapterFailed'); }
}

/** 从标准输入读取单个有界请求，仅向标准输出写一个 JSON。
 * Args: adapters 为受信任的客户端处理函数。
 * Returns: 请求处理完成后的 Promise。
 */
export async function main(adapters = defaultAdapters) {
  initializeLogging();
  const started=Date.now();
  const chunks = [];
  let size = 0;
  for await (const chunk of process.stdin) {
    size += chunk.length;
    if (size > MAX_PROTOCOL_BYTES) {
      logger.warn('request_rejected',{code:'InputLimitExceeded'});
      process.stdout.write(JSON.stringify({ ok: false, error: { code: 'InputLimitExceeded', stage: 'protocol', message: 'InputLimitExceeded', retryable: false } }));
      process.stdin.destroy();
      return;
    }
    chunks.push(chunk);
  }
  let text;
  try {
    text = new TextDecoder('utf-8', { fatal: true }).decode(Buffer.concat(chunks));
  } catch {
    logger.warn('request_rejected',{code:'InvalidUtf8'});
    process.stdout.write(JSON.stringify({ ok: false, error: { code: 'InvalidUtf8', stage: 'protocol', message: 'InvalidUtf8', retryable: false } }));
    return;
  }
  const parsed = parseRequest(text);
  const fields=parsed.ok?{operation:parsed.value.operation,requestId:parsed.value.requestId,clientKind:parsed.value.client.kind}:{};
  if(parsed.ok)logger.debug('request_received',fields);
  const result = parsed.ok ? await dispatch(parsed.value, adapters) : parsed;
  if(fields.operation==='probe' && result.ok){
    fields.version=result.result.version;
    for(const key of ['newSession','resumeExact','listSessions'])fields[key]=result.result.capabilities[key];
  }
  if(fields.operation==='list-sessions' && result.ok){
    fields.sessionCount=result.result.entries.length;
    fields.complete=result.result.complete;
    fields.hasNextPage=Boolean(result.result.nextCursor);
    fields.issueCount=result.result.errors.length;
    const counts=new Map();
    for(const {code} of result.result.errors)counts.set(code,(counts.get(code)??0)+1);
    for(const [code,issueCount] of counts)logger.warn('catalog_issue',{...fields,code,issueCount});
  }
  const hasCatalogErrors = fields.operation==='list-sessions' && fields.issueCount>0;
  logger[result.ok && !hasCatalogErrors?'debug':'warn']('request_complete',{...fields,ok:result.ok,code:result.error?.code,durationMs:Date.now()-started});
  process.stdout.write(JSON.stringify(result));
}
if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) await main();

