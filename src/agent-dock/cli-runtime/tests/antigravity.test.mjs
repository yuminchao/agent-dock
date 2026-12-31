import test from 'node:test';
import assert from 'node:assert/strict';
import path from 'node:path';
import { mkdtemp, writeFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { probe, prepare, listSessions } from '../clients/antigravity.mjs';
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
    const probed = await probe(request, runtime);
    assert.equal(probed.capabilities.resumeExact, true);
    assert.equal(probed.capabilities.listSessions, true);
    await prepare(request, runtime);
    assert.deepEqual(JSON.parse(await readFile(request.privateResourceDirectory, 'launch-plan.json')).argv, ['--conversation', nativeSessionId]);
    await assert.rejects(prepare({ ...request, session: { ...request.session, nativeSessionId: '--continue' } }, runtime),
      { code: 'InvalidNativeSessionId' });

    // 验证 --no-server 前置参数与二进制指纹探测缓存
    const cacheFile = path.join(root, 'agy-cache.json');
    let runCalls = 0;
    const cachedRuntime = {
      probeCachePath: cacheFile,
      runProcess: async (_, args) => {
        runCalls += 1;
        return { code: 0, stdout: args[0] === '--version' ? '1.6.2\n' : '  --conversation  Resume\n  --no-server  Embedded\n' };
      },
    };
    const req2 = { ...request, requestId: 'b', privateResourceDirectory: path.join(root, 'res2') };
    await prepare(req2, cachedRuntime);
    assert.equal(runCalls, 2);
    assert.deepEqual(JSON.parse(await readFile(req2.privateResourceDirectory, 'launch-plan.json')).argv, ['--no-server', '--conversation', nativeSessionId]);
    const req3 = { ...request, requestId: 'c', operation: 'prepare-new', session: { appSessionId: 's2' }, privateResourceDirectory: path.join(root, 'res3') };
    await prepare(req3, cachedRuntime);
    assert.equal(runCalls, 2); // 命中指纹缓存，未再次拉起 agy.exe
    assert.deepEqual(JSON.parse(await readFile(req3.privateResourceDirectory, 'launch-plan.json')).argv, ['--no-server']);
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

test('Antigravity 只读目录按项目过滤、排除子会话、回退预览标题并解析 7 位小数时间戳', async () => {
  const { DatabaseSync } = await import('node:sqlite');
  const { mkdir } = await import('node:fs/promises');
  const { pathToFileURL } = await import('node:url');
  const root = await mkdtemp(path.join(tmpdir(), 'ad-agy-cat-'));
  try {
    const project = path.join(root, 'proj');
    const other = path.join(root, 'other');
    const agyHome = path.join(root, 'agy-home');
    await mkdir(project, { recursive: true });
    await mkdir(other, { recursive: true });
    await mkdir(agyHome, { recursive: true });

    const dbPath = path.join(agyHome, 'conversation_summaries.db');
    const db = new DatabaseSync(dbPath);
    db.exec(`CREATE TABLE conversation_summaries (
      conversation_id TEXT PRIMARY KEY,
      title TEXT NOT NULL DEFAULT '',
      preview TEXT NOT NULL DEFAULT '',
      workspace_uris TEXT NOT NULL,
      last_modified_time DATETIME NOT NULL,
      parent_conversation_id TEXT NOT NULL DEFAULT '',
      nesting_depth INTEGER NOT NULL DEFAULT 0
    )`);
    const projUri = JSON.stringify([pathToFileURL(project).href]);
    const otherUri = JSON.stringify([pathToFileURL(other).href]);
    const insert = db.prepare('INSERT INTO conversation_summaries VALUES (?, ?, ?, ?, ?, ?, ?)');
    insert.run('11111111-1111-4111-8111-111111111111', '新标题', '原始预览', projUri, '2026-12-05 09:07:24.5447911+00:00', '', 0);
    insert.run('22222222-2222-4222-8222-222222222222', '', '第一行\n第二行预览', projUri, '2026-12-05 09:10:09.7411751+00:00', '', 0);
    insert.run('33333333-3333-4333-8333-333333333333', '子会话', 'sub', projUri, '2026-12-05 09:11:00.0000000+00:00', '11111111-1111-4111-8111-111111111111', 1);
    insert.run('44444444-4444-4444-8444-444444444444', '其他项目', 'other', otherUri, '2026-12-05 09:12:00.0000000+00:00', '', 0);
    db.close();

    const request = {
      requestId: 'cat-1',
      operation: 'list-sessions',
      client: { kind: 'antigravity', configuredPath: path.join(root, 'agy.exe') },
      scope: { workspaceId: 'w', agentId: 'a', projectPath: project },
    };
    const runtime = {
      env: { ...process.env, ANTIGRAVITY_CLI_HOME: agyHome },
      probe: async () => ({ configuredPath: request.client.configuredPath, resolvedExecutable: request.client.configuredPath, version: '1.5.24', capabilities: { listSessions: true } }),
    };

    const page = await listSessions(request, runtime);
    assert.equal(page.complete, true);
    assert.equal(page.errors.length, 0);
    assert.equal(page.entries.length, 2);
    assert.equal(page.entries[0].nativeId, '11111111-1111-4111-8111-111111111111');
    assert.equal(page.entries[0].title, '新标题');
    assert.equal(page.entries[0].updatedAt, Date.parse('2026-12-05T09:07:24.544+00:00'));
    assert.equal(page.entries[1].nativeId, '22222222-2222-4222-8222-222222222222');
    assert.equal(page.entries[1].title, '第一行 第二行预览');

    // 修改标题后应触发 SourceRevisionMismatch。
    const db2 = new DatabaseSync(dbPath);
    db2.prepare('UPDATE conversation_summaries SET title = ? WHERE conversation_id = ?').run('已改名标题', '11111111-1111-4111-8111-111111111111');
    db2.close();
    await assert.rejects(listSessions({ ...request, sourceRevision: page.sourceRevision }, runtime), { code: 'SourceRevisionMismatch' });
    const updated = await listSessions(request, runtime);
    assert.equal(updated.entries[0].title, '已改名标题');
  } finally { await rm(root, { recursive: true }); }
});

test('Antigravity 目录在数据库缺失时返回空页，缺列时报错 UnsupportedMetadataSchema', async () => {
  const { DatabaseSync } = await import('node:sqlite');
  const { mkdir } = await import('node:fs/promises');
  const root = await mkdtemp(path.join(tmpdir(), 'ad-agy-empty-'));
  try {
    const project = path.join(root, 'proj');
    const missingHome = path.join(root, 'missing-home');
    const brokenHome = path.join(root, 'broken-home');
    await mkdir(project, { recursive: true });
    await mkdir(brokenHome, { recursive: true });
    const request = {
      requestId: 'cat-2',
      operation: 'list-sessions',
      client: { kind: 'antigravity', configuredPath: path.join(root, 'agy.exe') },
      scope: { workspaceId: 'w', agentId: 'a', projectPath: project },
    };
    const fakeProbe = async () => ({ configuredPath: request.client.configuredPath, resolvedExecutable: request.client.configuredPath, version: '1.5.24', capabilities: { listSessions: true } });

    const empty = await listSessions(request, { env: { ...process.env, ANTIGRAVITY_CLI_HOME: missingHome }, probe: fakeProbe });
    assert.deepEqual(empty.entries, []);
    assert.equal(empty.complete, true);

    const db = new DatabaseSync(path.join(brokenHome, 'conversation_summaries.db'));
    db.exec('CREATE TABLE conversation_summaries (conversation_id TEXT PRIMARY KEY)');
    db.close();
    await assert.rejects(
      listSessions(request, { env: { ...process.env, ANTIGRAVITY_CLI_HOME: brokenHome }, probe: fakeProbe }),
      { code: 'UnsupportedMetadataSchema' }
    );
  } finally { await rm(root, { recursive: true }); }
});

test('Antigravity 目录允许数据根目录为软链或 Junction，同时保留错误码透传', async () => {
  const { DatabaseSync } = await import('node:sqlite');
  const { mkdir, symlink } = await import('node:fs/promises');
  const { pathToFileURL } = await import('node:url');
  const { createClientHandler, dispatch } = await import('../driver.mjs');
  const root = await mkdtemp(path.join(tmpdir(), 'ad-agy-link-'));
  try {
    const project = path.join(root, 'proj');
    const realHome = path.join(root, 'real-home');
    const linkedHome = path.join(root, 'linked-home');
    await mkdir(project, { recursive: true });
    await mkdir(realHome, { recursive: true });
    await symlink(realHome, linkedHome, process.platform === 'win32' ? 'junction' : 'dir');

    const dbPath = path.join(realHome, 'conversation_summaries.db');
    const db = new DatabaseSync(dbPath);
    db.exec(`CREATE TABLE conversation_summaries (
      conversation_id TEXT PRIMARY KEY,
      title TEXT NOT NULL DEFAULT '',
      preview TEXT NOT NULL DEFAULT '',
      workspace_uris TEXT NOT NULL,
      last_modified_time DATETIME NOT NULL,
      parent_conversation_id TEXT NOT NULL DEFAULT '',
      nesting_depth INTEGER NOT NULL DEFAULT 0
    )`);
    db.prepare('INSERT INTO conversation_summaries VALUES (?, ?, ?, ?, ?, ?, ?)').run(
      '55555555-5555-4555-8555-555555555555', '软链目录会话', 'preview',
      JSON.stringify([pathToFileURL(project).href]), '2026-12-07 10:00:00+00:00', '', 0
    );
    db.close();

    const request = {
      protocolVersion: 1,
      requestId: 'cat-link',
      operation: 'list-sessions',
      client: { kind: 'antigravity', configuredPath: path.join(root, 'agy.exe') },
      scope: { workspaceId: 'w', agentId: 'a', projectPath: project },
    };
    const fakeProbe = async () => ({ configuredPath: request.client.configuredPath, resolvedExecutable: request.client.configuredPath, version: '1.5.24', capabilities: { listSessions: true } });

    const page = await listSessions(request, { env: { ...process.env, ANTIGRAVITY_CLI_HOME: linkedHome }, probe: fakeProbe });
    assert.equal(page.complete, true);
    assert.equal(page.entries.length, 1);
    assert.equal(page.entries[0].title, '软链目录会话');

    for (const code of ['LinkedMetadata', 'ReadFailed', 'MetadataLimit']) {
      const handler = createClientHandler({ listSessions: async () => { throw Object.assign(new Error(code), { code }); } });
      const reply = await dispatch(request, { antigravity: handler });
      assert.equal(reply.ok, false);
      assert.equal(reply.error.code, code);
    }
  } finally { await rm(root, { recursive: true }); }
});
