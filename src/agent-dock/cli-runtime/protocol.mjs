import { readFileSync } from 'node:fs';
import { rejectDuplicateKeys } from './common/strict-json.mjs';
export const MAX_PROTOCOL_BYTES = 1048576;
export const schema = JSON.parse(readFileSync(new URL('./protocol-v1.schema.json', import.meta.url), 'utf8'));
const fail = (code, message = code) => ({ ok: false, error: { code, stage: 'protocol', message, retryable: false } });

/** 依照统一 schema 校验对象；禁止未知字段。
 * Args: value 为待校验数据，rule 为 schema 节点。
 * Returns: 是否满足所有结构约束。
 */
function matches(value, rule) {
  if (rule.format === 'uri') {
    try {
      const url = new URL(value);
      if (url.protocol !== 'https:' || !url.hostname) return false;
    } catch { return false; }
  }
  if (rule.$ref) return matches(value, schema.$defs[rule.$ref.split('/').at(-1)]);
  if (rule.oneOf) return rule.oneOf.filter(r => matches(value, r)).length === 1;
  if ('const' in rule && value !== rule.const) return false;
  if (rule.enum && !rule.enum.includes(value)) return false;
  if (rule.type === 'object') {
    if (!value || typeof value !== 'object' || Array.isArray(value)) return false;
    if ((rule.required ?? []).some(k => !Object.hasOwn(value, k))) return false;
    return Object.keys(value).every(k => Object.hasOwn(rule.properties, k) ? matches(value[k], rule.properties[k]) : rule.additionalProperties !== false);
  }
  if (rule.type === 'array') return Array.isArray(value) && value.length >= (rule.minItems ?? 0) && value.length <= (rule.maxItems ?? Infinity) && value.every(v => matches(v, rule.items));
  if (rule.type === 'string') return typeof value === 'string' && value.length >= (rule.minLength ?? 0) && value.length <= (rule.maxLength ?? Infinity) && !value.includes('\0') && (!rule.pattern || new RegExp(rule.pattern).test(value));
  if (rule.type === 'integer') return Number.isSafeInteger(value) && value >= (rule.minimum ?? -Infinity) && value <= (rule.maximum ?? Infinity);
  if (rule.type === 'boolean') return typeof value === 'boolean';
  return true;
}

/** 解析单条有界 JSON，先确认语法有效再扫描重复键。
 * Args: text 为 UTF-8 请求或响应文本。
 * Returns: 成功时含 value，失败时含结构化错误。
 */
export function parseJson(text) {
  if (typeof text !== 'string' || Buffer.byteLength(text, 'utf8') > MAX_PROTOCOL_BYTES) return fail('InputLimitExceeded');
  try {
    const value = JSON.parse(text);
    rejectDuplicateKeys(text);
    return { ok: true, value };
  } catch { return fail('InvalidJson'); }
}

/** 校验请求的操作和身份边界。
 * Args: request 为已解析对象。
 * Returns: 校验结果。
 */
export function validateRequest(request) {
  if (request?.operation === 'prepare-resume' && !request.session?.nativeSessionId) return fail('MissingNativeSessionId');
  if (!matches(request, schema.$defs.request)) return fail('InvalidRequest');
  return { ok: true, value: request };
}
export function parseRequest(text) {
  const parsed = parseJson(text);
  return parsed.ok ? validateRequest(parsed.value) : parsed;
}

/** 校验响应结构以及请求关联，拒绝跨会话或跨代次返回。
 * Args: reply 为响应对象，request 为原请求。
 * Returns: 校验结果。
 */
export function validateResponse(reply, request) {
  if (!matches(reply, schema.$defs.response)) return fail('InvalidResponse');
  const equal = (a, b) => {
    if (a === b) return true;
    if (!a || !b || typeof a !== 'object' || typeof b !== 'object') return false;
    return Object.keys(a).length === Object.keys(b).length && Object.keys(a).every(k => Object.hasOwn(b, k) && equal(a[k], b[k]));
  };
  if (reply.requestId !== request.requestId || reply.operation !== request.operation || !equal(reply.scope, request.scope)) return fail('ResponseScopeMismatch');
  if (request.instance && (!equal(reply.instance, request.instance) || !equal(reply.session, request.session))) return fail('ResponseInstanceMismatch');
  if (reply.ok && reply.operation === 'list-sessions') {
    const page = reply.result;
    if (page.complete ? Boolean(page.nextCursor) || page.errors.length > 0 : !page.nextCursor && !page.errors.length) return fail('InvalidPagination');
    if (request.sourceRevision && request.sourceRevision !== page.sourceRevision) return fail('SourceRevisionMismatch');
  }
  return { ok: true, value: reply };
}
