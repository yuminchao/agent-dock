import net from 'node:net';
import assert from 'node:assert/strict';
import {mkdtemp,writeFile,readFile,mkdir} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join,resolve} from 'node:path';
import {pathToFileURL,fileURLToPath} from 'node:url';

// 调用固定官方 harness，所有 CLI 数据留在独立 fixture，永不访问个人 DSH_HOME。
const official=resolve(process.argv[2]);
const {runTuiPtySmoke}=await import(pathToFileURL(join(official,'apps/cli/tests/pty-harness.ts')));
const cwd=await mkdtemp(join(tmpdir(),'agent-dock-dsh-source-'));
const endpoint=`\\\\.\\pipe\\agent-dock-dsh-source-test-${process.pid}`;
const frames=[];const sockets=new Set();
const server=net.createServer(socket=>{sockets.add(socket);socket.on('close',()=>sockets.delete(socket));socket.on('error',()=>{});let buffer='';socket.on('data',chunk=>{buffer+=chunk.toString();if(!buffer.includes('\n'))return;const frame=JSON.parse(buffer.split('\n')[0]);frames.push(frame);socket.end(JSON.stringify({opening:{personal_summary:'PERSONAL_MEMORY_FIXTURE',project_summary:'PROJECT_MEMORY_FIXTURE',notes:[{scope:'project',name:'note-fixture',description:'INDEX_ONLY_FIXTURE'}]}})+'\n');});});
await new Promise(resolve=>server.listen(endpoint,resolve));
const config=join(cwd,'source.yaml');
const fixture=await readFile(join(official,'apps/cli/tests/fixtures/tui-scripted.cordis.yml'),'utf8');
const plugin=fileURLToPath(new URL('./source-plugin.mjs',import.meta.url));
await writeFile(config,fixture+`\n- insert:\n    - id: agent-dock-dsh-source\n      name: ${JSON.stringify(pathToFileURL(plugin).href)}\n      config:\n        endpoint: ${JSON.stringify(endpoint)}\n        opening: true\n`);
try{
 const output=await runTuiPtySmoke({label:'Agent Dock official dsh source',tempDirPrefix:'dsh-source-',cwd,binScript:join(official,'apps/cli/src/bin.ts'),configPath:config,tsconfigPath:join(official,'tsconfig.json'),timeoutMs:60000,env:{DSH_EXAMPLE_MODE:'lib',DSH_SESSION_TELEMETRY:'0',DEEPSEEK_API_KEY:'',OPENAI_API_KEY:'',ANTHROPIC_API_KEY:''},prepare:async dir=>{await mkdir(join(dir,'.dsh'),{recursive:true});},actions:[{waitFor:'scripted TUI ready.',send:'/model\r'},{waitFor:'Select model',send:'\x1b[B\x1b[Z\r'},{waitFor:'Model selected: tui-scripted/tui-scripted-model-pro.',send:'exercise the TUI\r'},{waitFor:'How should the scripted run proceed?',send:' \tRelease notes\r'},{waitFor:'Scripted TUI run complete.',send:'/exit\r'}]});
 await writeFile(join(cwd,'terminal.txt'),output);
 assert.ok(frames.some(x=>x.event.request==='opening'));
 const first=frames.find(x=>x.event.native_event?.type==='request/header');
 assert.ok(first.event.native_event.data.header.system.includes('PERSONAL_MEMORY_FIXTURE'));
 assert.ok(first.event.native_event.data.header.system.includes('PROJECT_MEMORY_FIXTURE'));
 assert.ok(first.event.native_event.data.header.system.includes('INDEX_ONLY_FIXTURE'));
 const events=frames.filter(x=>x.event.native_event);
 for(const type of ['user/message','assistant/message','tool/result'])assert.ok(events.some(x=>x.event.native_event.type===type),type);
 assert.ok(events.every(x=>!['assistant/chunk','tool/call'].includes(x.event.native_event.type)));
 assert.ok(events.some(x=>x.event.native_event.type==='assistant/message'&&x.event.native_event.data.message.content.some(block=>block.type==='tool-call'&&block.id)));
 assert.equal(new Set(events.map(x=>x.event.session.id)).size,1);
 assert.equal(new Set(events.map(x=>x.event_id)).size,events.length);
 console.log(JSON.stringify({cwd,frames:frames.length,types:[...new Set(events.map(x=>x.event.native_event.type))]}));
}finally{await writeFile(join(cwd,'captured-source.json'),JSON.stringify(frames,null,2));for(const socket of sockets)socket.destroy();server.close();}

// 官方 Windows node-pty helper 留有宿主句柄；所有断言及文件写入完成后退出。
process.exit(0);
