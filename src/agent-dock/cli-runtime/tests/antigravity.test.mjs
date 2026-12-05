import test from 'node:test';
import assert from 'node:assert/strict';
import path from 'node:path';
import { mkdtemp, writeFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { probe, prepare } from '../clients/antigravity.mjs';
import { readFile } from '../common/resources.mjs';

test('Antigravity 探测原生入口并用精确原生 ID 启动 TUI', async () => {
  const root = await mkdtemp(path.join(tmpdir(), 'ad-agy-'));
  try {
    const executable = path.join(root, 'agy.exe');
    await writeFile(executable, '');
    const nativeSessionId = '00000000-1111-4222-8333-444444444444';
    const request = {
      requestId: 'a', operation: 'prepare-resume',
      client: { kind: 'antigravity', configuredPath: executable },
      scope: { workspaceId: 'w', agentId: 'a', projectPath: root },
      instance: { id: 'i', generation: 1 }, session: { appSessionId: 's', nativeSessionId },
      privateResourceDirectory: path.join(root, 'resources'),
    };
    const runtime = { runProcess: async (_, args) => ({
      code: 0, stdout: args[0] === '--version' ? '1.5.24\n' : '  --conversation  Resume by ID\n',
    }) };
    assert.equal((await probe(request, runtime)).capabilities.resumeExact, true);
    await prepare(request, runtime);
    assert.deepEqual(JSON.parse(await readFile(request.privateResourceDirectory, 'launch-plan.json')).argv, ['--conversation', nativeSessionId]);
    await assert.rejects(prepare({ ...request, session: { ...request.session, nativeSessionId: '--continue' } }, runtime),
      { code: 'InvalidNativeSessionId' });
  } finally { await rm(root, { recursive: true }); }
});

test('Antigravity 工作区配置保留用户条目，Hook 通过当前实例管道返回注入步骤', async () => {
  const { installWorkspaceIntegration } = await import('../clients/antigravity-config.mjs');
  const { mkdir, readFile: readText } = await import('node:fs/promises');
  const { createServer } = await import('node:net');
  const { randomUUID } = await import('node:crypto');
  const { fileURLToPath } = await import('node:url');
  const { runProcess } = await import('../common/process.mjs');
  const root = await mkdtemp(path.join(tmpdir(), 'ad-agy-hook-'));
  const script = fileURLToPath(new URL('../clients/antigravity-bridge.mjs', import.meta.url));
  const endpoint = '\\\\.\\pipe\\agent-dock-' + randomUUID();
  let frame;
  const server = createServer(socket => {
    let input = '';
    socket.on('data', chunk => {
      input += chunk;
      if (!input.endsWith('\n')) return;
      frame = JSON.parse(input);
      socket.end(JSON.stringify({ opening: { personal_summary: 'personal', project_summary: 'project', notes: [] } }) + '\n');
    });
  });
  try {
    await mkdir(path.join(root, '.agents'));
    const config = path.join(root, '.agents', 'hooks.json');
    await writeFile(config, JSON.stringify({ lint: { Stop: [{ command: 'lint' }] } }));
    await Promise.all([
      installWorkspaceIntegration(root, process.execPath, script),
      installWorkspaceIntegration(root, process.execPath, script),
    ]);
    const hooks = JSON.parse(await readText(config, 'utf8'));
    assert.equal(hooks.lint.Stop[0].command, 'lint');
    assert.ok(hooks['agent-dock'].SessionStart[0].command.includes(script));
    const mcp = JSON.parse(await readText(path.join(root, '.agents', 'mcp_config.json'), 'utf8'));
    assert.deepEqual(mcp.mcpServers.agent_dock_memory.args, [script, 'mcp']);
    if (process.platform !== 'win32') return;
    await new Promise((resolve, reject) => server.once('error', reject).listen(endpoint, resolve));
    const input = { hookEventName: 'PreInvocation', conversationId: '00000000-1111-4222-8333-444444444444',
      cwd: root, lastUserInput: '不转发此文本' };
    const output = await runProcess(process.execPath, [script, 'hook'], {
      input: JSON.stringify(input), env: { AGENT_DOCK_EVENT_PIPE: endpoint }, timeoutMs: 3000,
    });
    assert.equal(output.code, 0);
    assert.equal(frame.protocol, 'agent-dock-antigravity-hook-v1');
    assert.deepEqual(frame.event, { hookEventName: input.hookEventName, conversationId: input.conversationId, cwd: input.cwd });
    assert.deepEqual(Object.keys(JSON.parse(output.stdout).injectSteps[0].systemMessage), ['systemMessage']);
    assert.match(JSON.parse(output.stdout).injectSteps[0].systemMessage.systemMessage, /"project_summary":"project"/);
  } finally {
    if (server.listening) await new Promise(resolve => server.close(resolve));
    await rm(root, { recursive: true });
  }
});

test('Antigravity 启动时迁移旧发行目录的配置并保留用户条目', async () => {
  const { installWorkspaceIntegration } = await import('../clients/antigravity-config.mjs');
  const { readFile: readText, mkdir } = await import('node:fs/promises');
  const root = await mkdtemp(path.join(tmpdir(), 'ad-agy-move-'));
  try {
    const project = path.join(root, 'project');
    const oldRelease = path.join(root, 'old release');
    const newRelease = path.join(root, 'new release');
    const node = ['runtime', 'node', 'node.exe'];
    const script = ['cli-runtime', 'clients', 'antigravity-bridge.mjs'];
    const workspaceConfig = path.join(project, '.agents');
    await mkdir(workspaceConfig, { recursive: true });
    const config = path.join(workspaceConfig, 'mcp_config.json');
    await writeFile(config, JSON.stringify({ mcpServers: { custom: { command: 'example.exe' } } }));
    await installWorkspaceIntegration(project, path.join(oldRelease, ...node), path.join(oldRelease, ...script));
    await installWorkspaceIntegration(project, path.join(newRelease, ...node), path.join(newRelease, ...script));
    const hooks = JSON.parse(await readText(path.join(workspaceConfig, 'hooks.json'), 'utf8'));
    assert.ok(hooks['agent-dock'].SessionStart[0].command.includes(path.join(newRelease, ...script)));
    const mcp = JSON.parse(await readText(config, 'utf8'));
    assert.equal(mcp.mcpServers.agent_dock_memory.command, path.join(newRelease, ...node));
    assert.equal(mcp.mcpServers.custom.command, 'example.exe');
    mcp.mcpServers.agent_dock_memory = { command: 'my-tool.exe', args: [] };
    await writeFile(config, JSON.stringify(mcp));
    await assert.rejects(installWorkspaceIntegration(project, path.join(newRelease, ...node), path.join(newRelease, ...script)),
      /configuration key exists/);
    assert.equal(JSON.parse(await readText(config, 'utf8')).mcpServers.agent_dock_memory.command, 'my-tool.exe');
  } finally { await rm(root, { recursive: true }); }
});
