/** 创建固定版本只读开场hook参数，不注册历史写入工具。Args: nodePath/helperPath绝对路径。Returns: CLI argv。Raises: 无效路径。 */
export function openingConfig(nodePath,helperPath) {
 for(const value of [nodePath,helperPath])if(typeof value!=='string'||!(/^[A-Za-z]:[\\/]/.test(value)||value.startsWith('/'))||/[\0\r\n]/.test(value))throw TypeError('Absolute executable and helper paths required');
 const literal=JSON.stringify;
 const fields=['hook_event_name','session_id','cwd','transcript_path','source'];
 const input='{event={'+fields.map(key=>key+'='+literal('${'+key+'}')).join(',')+'}}';
 return ['--enable','hooks','--dangerously-bypass-hook-trust',
  '-c','mcp_servers.agent_dock_hook.command='+literal(nodePath),
  '-c','mcp_servers.agent_dock_hook.args=['+literal(helperPath)+']',
  '-c','mcp_servers.agent_dock_hook.env_vars=["AGENT_DOCK_EVENT_PIPE"]',
  '-c',`hooks.SessionStart=[{hooks=[{type="mcp_tool",server="agent_dock_hook",tool="forward_hook",timeout=8,input=${input}}]}]`];
}
