/** 仅封装固定版本正式根会话钩子。Args: event 官方输入；observedAt 捕获时钟；eventId 传输身份。Returns: 帧或null。Raises: 无。 */
export function hookFrame(event, observedAt, eventId) {
 if (!event || Array.isArray(event) || typeof event!=='object' ||
     typeof event.session_id!=='string' || !event.session_id || event.session_id.length>512 ||
     typeof event.cwd!=='string' || !event.cwd || event.agent_id!==undefined ||
     !Number.isSafeInteger(observedAt) || observedAt<0 || typeof eventId!=='string' || !eventId) return null;
 if (!['SessionStart','UserPromptSubmit','Stop','PostToolUse','SessionEnd'].includes(event.hook_event_name)) return null;
 if (event.hook_event_name==='SessionStart' && !['startup','resume','clear','compact','fork'].includes(event.source)) return null;
 if (['UserPromptSubmit','Stop','PostToolUse'].includes(event.hook_event_name) && (typeof event.turn_id!=='string' || !event.turn_id)) return null;
 return {protocol:'agent-dock-codex-source-v1',event_id:eventId,event:{source_version:'0.157.1',request:event.hook_event_name==='SessionStart'?'opening':'capture',native_event:event,observed_at_ms:observedAt}};
}

/** 限量输出两级摘要及索引，不转发条目正文。Args: response 宿主响应。Returns: 正式additionalContext或null。Raises: 无。 */
export function openingOutput(response) {
 const value=response?.opening;
 if (!value || typeof value.personal_summary!=='string' || typeof value.project_summary!=='string' || !Array.isArray(value.notes) || value.notes.length>1000) return null;
 const notes=[];
 for (const note of value.notes) {
  if (!note || !['scope','name','description'].every(k=>typeof note[k]==='string')) return null;
  notes.push({scope:note.scope,name:note.name,description:note.description});
 }
 const context=JSON.stringify({personal_summary:value.personal_summary,project_summary:value.project_summary,notes});
 if (Buffer.byteLength(context,'utf8')>262144 || (!value.personal_summary&&!value.project_summary&&!notes.length)) return null;
 return {hookSpecificOutput:{hookEventName:'SessionStart',additionalContext:context}};
}
