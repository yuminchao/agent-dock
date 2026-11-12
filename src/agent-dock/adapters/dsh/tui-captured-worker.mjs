import {readFile,writeFile,mkdir} from 'node:fs/promises';
import {join,resolve} from 'node:path';
import {pathToFileURL} from 'node:url';
import {setTimeout as delay} from 'node:timers/promises';

// 原生测试启动此根进程，再发布由真实 root/peer 认证的 SourceBroker 管道。
// Args: 官方固定源码、独立工作目录、端点文件、结果文件。
// Returns: 真实 ConPTY 输出及原生事件证据。Raises: 启动或官方交互失败。
const [officialArg,cwdArg,endpointFile,resultFile]=process.argv.slice(2);
const official=resolve(officialArg),cwd=resolve(cwdArg);
for(const key of Object.keys(process.env))if(/API.?KEY|TOKEN|SECRET|AUTH/i.test(key))delete process.env[key];
process.env.DSH_HOME=join(cwd,'.dsh');process.env.DSH_AGENTS_HOME=join(cwd,'.agents');process.env.DSH_SESSION_TELEMETRY='0';
const {runTuiPtySmoke}=await import(pathToFileURL(join(official,'apps/cli/tests/pty-harness.ts')));
let endpoint;
for(let retry=0;retry<600;retry++){try{endpoint=(await readFile(endpointFile,'utf8')).trim();if(endpoint)break;}catch{}await delay(25);}
if(!endpoint)throw Error('native broker endpoint was not published');
await mkdir(cwd,{recursive:true});
await mkdir(join(cwd,'.dsh'),{recursive:true});
const production=new URL('./source-plugin.mjs',import.meta.url).href;
const config=join(cwd,'source.yaml');
const fixture=await readFile(join(official,'apps/cli/tests/fixtures/tui-scripted.cordis.yml'),'utf8');
await writeFile(config,fixture+`\n- insert:\n    - id: agent-dock-dsh-source\n      name: ${JSON.stringify(production)}\n      config:\n        endpoint: ${JSON.stringify(endpoint)}\n        opening: true\n`);
const terminal=await runTuiPtySmoke({label:'Agent Dock native captured dsh',cwd,binScript:join(official,'apps/cli/src/bin.ts'),configPath:config,tsconfigPath:join(official,'tsconfig.json'),timeoutMs:60000,env:{DSH_EXAMPLE_MODE:'lib',DSH_SESSION_TELEMETRY:'0'},actions:[{waitFor:'scripted TUI ready.',send:'/model\r'},{waitFor:'Select model',send:'\x1b[B\x1b[Z\r'},{waitFor:'Model selected: tui-scripted/tui-scripted-model-pro.',send:'exercise the TUI\r'},{waitFor:'How should the scripted run proceed?',send:' \tRelease notes\r'},{waitFor:'Scripted TUI run complete.',send:'/exit\r'}]});
await writeFile(join(cwd,'terminal.txt'),terminal);
await writeFile(resultFile,JSON.stringify({terminal}));
process.exit(0);
