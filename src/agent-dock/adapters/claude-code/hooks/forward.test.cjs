// 合成输入验证真实子进程、命名管道传输以及无配置时的不阻塞行为。
const { test } = require('node:test');
const assert = require('node:assert/strict');
const net = require('node:net');
const { spawn } = require('node:child_process');
const path = require('node:path');
const fixture = require('../fixtures/user-prompt-submit.json');
test('official hook forwards bounded payload without CLI identities', async () => {
  const pipe = '\\\\.\\pipe\\agent-dock-fixture-' + process.pid;
  const server = net.createServer();
  await new Promise(resolve => server.listen(pipe, resolve));
  try {
    const frame = new Promise(resolve => server.once('connection', socket => {
      let data = '';
      socket.setEncoding('utf8');
      socket.on('data', chunk => data += chunk);
      socket.on('end', () => resolve(JSON.parse(data)));
    }));
    const child = spawn(process.execPath, [path.join(__dirname, 'forward.cjs')], {
      env: { ...process.env, AGENT_DOCK_EVENT_PIPE: pipe }, stdio: ['pipe', 'pipe', 'pipe']
    });
    const exited = new Promise(resolve => child.once('exit', resolve));
    child.stdin.end(JSON.stringify({ ...fixture, extra: {
      array: [true, false, null, -1.5e3, { key: 'escaped " quote and \\ slash' }],
      repeatedAcrossObjects: [{ key: 1 }, { key: 2 }], empty: {}
    }}));
    const result = await frame;
    assert.equal(await exited, 0);
    assert.match(result.event_id, /^[0-9a-f-]{36}$/);
    assert.deepEqual(result, { protocol: 'agent-dock-claude-hook-v2', event_id: result.event_id, event: {
      hook_event_name: 'UserPromptSubmit', session_id: fixture.session_id, cwd: fixture.cwd
    }});
  } finally { server.close(); }
});
test('only user prompts carry the pending notice and receipt', async () => {
  const pipe = '\\\\.\\pipe\\agent-dock-prompt-' + process.pid;
  const server = net.createServer(socket => socket.once('data', data => {
    const frame = JSON.parse(data);
    if (frame.event.hook_event_name === 'UserPromptSubmit') assert.equal(frame.event_id, 'turn-42');
    socket.end(JSON.stringify({prompt_context:{reminder:'check', notice:'<memory_update>synthetic</memory_update>',receipt:'abc'}})+'\n');
  }));
  await new Promise(resolve => server.listen(pipe, resolve));
  try {
    for (const hook_event_name of ['UserPromptSubmit','PostToolUse','Stop']) {
      const child = spawn(process.execPath, [path.join(__dirname, 'forward.cjs')], {
        env: { ...process.env, AGENT_DOCK_EVENT_PIPE: pipe }, stdio: ['pipe','pipe','pipe']
      });
      let output = '';
      child.stdout.on('data', chunk => output += chunk);
      const exited = new Promise(resolve => child.once('close', resolve));
      child.stdin.end(JSON.stringify({...fixture,hook_event_name,turn_id:'turn-42'}));
      assert.equal(await exited,0);
      if (hook_event_name !== 'UserPromptSubmit') assert.equal(output,'');
      else {
        const {hookSpecificOutput:result} = JSON.parse(output);
        assert.equal(result.hookEventName,hook_event_name);
        assert.match(result.additionalContext,/memory_update.*acknowledge_memory.*abc/s);
      }
    }
  } finally { server.close(); }
});
test('missing trusted receiver exits silently', async () => {
  const child = spawn(process.execPath, [path.join(__dirname, 'forward.cjs')], {
    env: { ...process.env, AGENT_DOCK_EVENT_PIPE: '' }, stdio: ['pipe', 'pipe', 'pipe']
  });
  let stdout = '';
  child.stdout.on('data', data => stdout += data);
  assert.equal(await new Promise(resolve => child.once('exit', resolve)), 0);
  assert.equal(stdout, '');
});

// 验证不可信输入在进入管道之前被静默拒绝。
// Args: 无。 Returns: 子进程断言结果。 Raises: 测试断言错误。
for (const [name, payload] of [
  ['null', 'null'],
  ['array', '[]'],
  ['duplicate event name', '{"hook_event_name":"PostToolUse","hook_event_name":"UserPromptSubmit","prompt":"synthetic"}'],
  ['nested duplicate keys', '{"hook_event_name":"UserPromptSubmit","prompt":"synthetic","extra":{"x":1,"x":2}}'],
  ['escaped duplicate keys', '{"hook_event_name":"UserPromptSubmit","prompt":"synthetic","extra":{"x":1,"\\u0078":2}}'],
  ['invalid UTF8', Buffer.concat([Buffer.from('{"hook_event_name":"UserPromptSubmit","prompt":"'), Buffer.from([0xff]), Buffer.from('"}')])],
  ['oversize', JSON.stringify({hook_event_name: 'UserPromptSubmit', prompt: 'x'.repeat(1114113)})]
]) {
  test('rejects ' + name + ' silently', { timeout: 5000 }, async () => {
    const pipe = '\\\\.\\pipe\\agent-dock-invalid-' + process.pid + '-' + name.replace(/\W/g, '');
    let connections = 0;
    const server = net.createServer(socket => { connections++; socket.resume(); });
    await new Promise(resolve => server.listen(pipe, resolve));
    try {
      const child = spawn(process.execPath, [path.join(__dirname, 'forward.cjs')], {
        env: { ...process.env, AGENT_DOCK_EVENT_PIPE: pipe }, stdio: ['pipe', 'pipe', 'pipe']
      });
      let stdout = '', stderr = '';
      child.stdout.on('data', data => stdout += data);
      child.stderr.on('data', data => stderr += data);
      const exited = new Promise(resolve => child.once('close', resolve));
      child.stdin.on('error', () => {});
      let input = Buffer.isBuffer(payload) ? payload : Buffer.from(payload);
      if (input[0] === 123) input = Buffer.concat([Buffer.from('{"session_id":'+JSON.stringify(fixture.session_id)+',"cwd":'+JSON.stringify(fixture.cwd)+','),input.subarray(1)]);
      child.stdin.end(input);
      assert.equal(await exited, 0);
      assert.equal(stdout, '');
      assert.equal(stderr, '');
      assert.equal(connections, 0);
    } finally { server.close(); }
  });
}

for (const enabled of [true,false]) {
 test('SessionStart formal context is '+(enabled?'scoped summaries and index':'silent when disabled'),async()=>{
  const pipe='\\\\.\\pipe\\agent-dock-opening-'+process.pid+'-'+enabled;
  const server=net.createServer(socket=>{
   let input='';socket.on('data',chunk=>{
    input+=chunk.toString();if(!input.includes('\n'))return;
    const frame=JSON.parse(input.trim());assert.equal(frame.event.hook_event_name,'SessionStart');
    socket.end(JSON.stringify({opening:enabled?{personal_summary:'personal',project_summary:'project',notes:[{scope:'project',name:'topic.md',description:'index-only'}]}:null})+'\n');
   });
  });
  await new Promise(r=>server.listen(pipe,r));
  try {
   const child=spawn(process.execPath,[path.join(__dirname,'forward.cjs')],{env:{...process.env,AGENT_DOCK_EVENT_PIPE:pipe},stdio:['pipe','pipe','pipe']});
   let output='';child.stdout.on('data',c=>output+=c.toString());
   const exit=new Promise(r=>child.once('exit',r));
   child.stdin.end(JSON.stringify({hook_event_name:'SessionStart',session_id:fixture.session_id,cwd:fixture.cwd}));
   assert.equal(await exit,0);
   if(!enabled)assert.equal(output,'');
   else {
    const result=JSON.parse(output);assert.equal(result.hookSpecificOutput.hookEventName,'SessionStart');
    const context=JSON.parse(result.hookSpecificOutput.additionalContext);
    assert.equal(context.personal_summary,'personal');assert.equal(context.project_summary,'project');
    assert.deepEqual(context.notes,[{scope:'project',name:'topic.md',description:'index-only'}]);
   }
  }finally{server.close();}
 });
}
for (const text of ['偏好使用中文回复','项目摘要与索引']) {
 test('SessionStart preserves split UTF8 '+text,async()=>{
  const pipe='\\\\.\\pipe\\agent-dock-utf8-'+process.pid+'-'+Buffer.byteLength(text);
  const server=net.createServer(socket=>{let input='';socket.on('data',chunk=>{input+=chunk.toString();if(!input.includes('\n'))return;
   const bytes=Buffer.from(JSON.stringify({opening:{personal_summary:text,project_summary:'项目',notes:[]}})+'\n');
   const split=bytes.indexOf(Buffer.from(text))+1;socket.write(bytes.subarray(0,split));setTimeout(()=>socket.end(bytes.subarray(split)),20);
  });});
  await new Promise(r=>server.listen(pipe,r));
  try{
   const child=spawn(process.execPath,[path.join(__dirname,'forward.cjs')],{env:{...process.env,AGENT_DOCK_EVENT_PIPE:pipe},stdio:['pipe','pipe','pipe']});
   let output='';child.stdout.setEncoding('utf8');child.stdout.on('data',chunk=>output+=chunk);
   const exited=new Promise(r=>child.once('exit',r));child.stdin.end(JSON.stringify({hook_event_name:'SessionStart',session_id:fixture.session_id,cwd:fixture.cwd}));
   assert.equal(await exited,0);const result=JSON.parse(output);
   assert.equal(JSON.parse(result.hookSpecificOutput.additionalContext).personal_summary,text);
  }finally{server.close();}
 });
}
