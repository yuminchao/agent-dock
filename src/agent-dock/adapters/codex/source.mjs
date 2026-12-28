import memory from '../common/memory-context.cjs';
const {formatOpeningMessage}=memory;

/** 仅封装固定版本正式根会话钩子。Args: event 官方输入；observedAt 捕获时钟；eventId 传输身份。Returns: 帧或null。Raises: 无。 */
export function hookFrame(event, observedAt, eventId) {
 if (!event || Array.isArray(event) || typeof event!=='object' ||
     typeof event.session_id!=='string' || !event.session_id || event.session_id.length>512 ||
     typeof event.cwd!=='string' || !event.cwd || event.agent_id!==undefined ||
     !Number.isSafeInteger(observedAt) || observedAt<0 || typeof eventId!=='string' || !eventId) return null;
 if (!['SessionStart','UserPromptSubmit','Stop','PostToolUse','SessionEnd'].includes(event.hook_event_name)) return null;
 if (event.hook_event_name==='SessionStart' && !['startup','resume','clear','compact','fork'].includes(event.source)) return null;
 if (['UserPromptSubmit','PostToolUse'].includes(event.hook_event_name) && (typeof event.turn_id!=='string' || !event.turn_id)) return null;
 const request=event.hook_event_name==='SessionStart'?'opening':event.hook_event_name==='Stop'?'discovery':'capture';
 const nativeEvent=request==='discovery'?{hook_event_name:'Stop',session_id:event.session_id,cwd:event.cwd,transcript_path:event.transcript_path}:event;
 return {protocol:'agent-dock-codex-source-v1',event_id:eventId,event:{source_version:'0.157.1',request,native_event:nativeEvent,observed_at_ms:observedAt}};
}

/** 限量输出两级摘要及索引，不转发条目正文。Args: response 宿主响应。Returns: 正式additionalContext或null。Raises: 无。 */
export function openingOutput(response) {
 const context=formatOpeningMessage(response?.opening);
 if(context===null)return null;
 return {hookSpecificOutput:{hookEventName:'SessionStart',additionalContext:context}};
}
