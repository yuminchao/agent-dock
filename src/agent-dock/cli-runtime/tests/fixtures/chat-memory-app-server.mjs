import { createInterface } from 'node:readline';
import { connectCodexAppServer, probe } from '../../clients/codex.mjs';

const lines = createInterface({ input: process.stdin })[Symbol.asyncIterator]();
const cwd = process.cwd();
const { resolvedExecutable } = await probe({ client: { configuredPath: '' }, cwd });
const connection = connectCodexAppServer(resolvedExecutable, { cwd, env: { CODEX_HOME: cwd } });
try {
  await connection.request('initialize', { clientInfo: { name: 'agent-dock-isolation-test', version: '1' } });
  connection.notify('initialized');
  process.stdout.write(JSON.stringify({
    event: 'hostRequest',
    payload: { id: 1, method: 'bindProcess', params: { pid: connection.pid } },
  }) + '\n');
  const response = JSON.parse((await lines.next()).value);
  const config = response.params.result.config;
  if (!config.mcp_servers.agent_dock_memory.enabled) throw new Error('Memory bridge was not bound');
  const { thread } = await connection.request('thread/start', { cwd, config, ephemeral: true });
  const result = await connection.request('mcpServer/tool/call', {
    threadId: thread.id, server: 'agent_dock_memory', tool: 'memory_read',
    arguments: { scope: 'project', name: 'MEMORY.md' },
  });
  process.stdout.write(JSON.stringify({ result }) + '\n');
} catch (error) {
  process.stdout.write(JSON.stringify({ error: error.code ?? error.message }) + '\n');
  process.exitCode = 1;
} finally {
  connection.close();
  process.stdin.destroy();
}
