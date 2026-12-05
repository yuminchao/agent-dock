/** 校验来源版本；缺省兼容旧宿主。Args: version 版本。Returns: 支持版本或 null。Raises: 无。 */
export function sourceVersion(version){return version===undefined?'1.17.11':['1.17.11','1.19.5'].includes(version)?version:null;}
import jsonc from './vendor/jsonc-parser/lib/umd/main.js';
/** 解析官方JSONC配置。Args: content 配置文本。Returns: 对象。Raises: 无效配置。 */
export function parseConfig(content){const errors=[];const value=jsonc.parse(content,errors,{allowTrailingComma:true});if(errors.length || !value || Array.isArray(value) || typeof value!=='object')throw new TypeError('Invalid config');return value;}
/** 合并会话级配置，不读取或改写用户配置文件。Args: content 原内容；url 插件地址。Returns: 合并对象。Raises: 无效 JSON。 */
export function mergeConfig(content, url) {
 const config=content ? parseConfig(content) : {};
 if (!config || Array.isArray(config) || typeof config!=='object' || (config.plugin!==undefined && !Array.isArray(config.plugin))) throw new TypeError('Invalid config');
 return {...config,plugin:[...(config.plugin??[]),url]};
}
/** 仅通过官方单消息 endpoint 获取当前会话快照。Args: event 官方事件；state 会话；client SDK。Returns: 版本化载荷或 null。Raises: SDK错误由插件边界捕获。 */
export async function captureEvent(event,state,client,signal) {
 if (!sourceVersion(state.clientVersion)) return null;
 if (!event || !['message.updated','message.part.updated','message.part.delta'].includes(event.type)) return null;
 const p=event.properties;
 const sid=p?.info?.sessionID??p?.part?.sessionID??p?.sessionID;
 const mid=p?.info?.id??p?.part?.messageID??p?.messageID;
 if (!state.sessionID || sid!==state.sessionID || typeof mid!=='string') return null;
 const requestSignal=signal?AbortSignal.any([signal,AbortSignal.timeout(2000)]):AbortSignal.timeout(2000);
 const response=await boundedRequest(()=>client.session.message({path:{id:sid,messageID:mid},signal:requestSignal}),requestSignal);
 const message=response.data;
 if (!message || message.info?.sessionID!==sid || message.info?.id!==mid || !['user','assistant'].includes(message.info.role) || !Array.isArray(message.parts)) return null;
 // 官方先发布空消息容器，再发布part；无正文容器不构造History的无效空snapshot。
 if(message.parts.length===0)return null;
 if (message.parts.some(x=>x.sessionID!==sid || x.messageID!==mid || typeof x.id!=='string')) return null;
 return {source_version:sourceVersion(state.clientVersion),native_event:event,message};
}

/** 只读取宿主明确指定的恢复会话元数据，不枚举旧消息。
 * Args: state 预绑定会话；client SDK；directory 项目目录；signal 取消。
 * Returns: 元数据opening或null。Raises: SDK失败或deadline。
 */
export async function captureOpening(state,client,directory,signal) {
 if(!state.sessionID||!sourceVersion(state.clientVersion))return null;
 const requestSignal=signal?AbortSignal.any([signal,AbortSignal.timeout(2000)]):AbortSignal.timeout(2000);
 const response=await boundedRequest(()=>client.session.get({path:{id:state.sessionID},signal:requestSignal}),requestSignal);
 const info=response.data;
 if(!info||(info.parentID!==undefined&&info.parentID!==null)||info.id!==state.sessionID||info.directory!==directory||(typeof info.version!=='string'||!info.version||info.version.length>128))return null;
 return {source_version:sourceVersion(state.clientVersion),request:'opening',native_event:{type:'session.bound',properties:{info}}};
}

/** 即使SDK忽略signal也按deadline返回。Args: request SDK调用；signal 取消信号。Returns: 响应。Raises: 超时或SDK错误。 */
function boundedRequest(request,signal){return new Promise((resolve,reject)=>{const abort=()=>reject(new Error('CaptureDeadline'));if(signal.aborted){abort();return;}signal.addEventListener('abort',abort,{once:true});Promise.resolve().then(request).then(resolve,reject).finally(()=>signal.removeEventListener('abort',abort));});}

/** 提取正式无正文元数据。Args: event 事件；state 精确绑定；directory 项目。Returns: 载荷或 null。Raises: 无。 */
export function captureMetadata(event,state,directory){
 const version=sourceVersion(state.clientVersion);if(!version||!state.sessionID)return null;
 const p=event?.properties;
 if(event?.type==='session.updated'){
  if(p?.info?.id!==state.sessionID||(p.info.parentID!==undefined&&p.info.parentID!==null)||p.info.directory!==directory||(typeof p.info.version!=='string'||!p.info.version||p.info.version.length>128)||typeof p.info.title!=='string')return null;
 }else if(event?.type==='session.status'){
  if(p?.sessionID!==state.sessionID||!['busy','idle'].includes(p?.status?.type))return null;
 }else return null;
 return {source_version:version,native_event:event};
}
