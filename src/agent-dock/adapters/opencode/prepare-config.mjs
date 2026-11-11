import {readFileSync} from 'node:fs';
import {mergeConfig,parseConfig} from './capture-core.mjs';
try {
 const managed=JSON.parse(readFileSync(process.argv[2],'utf8'));
 const existing=process.env.OPENCODE_CONFIG_CONTENT;
 let result=existing?parseConfig(existing):{};
 if(!result || Array.isArray(result) || typeof result!=='object')throw Error();
 for(const plugin of managed.plugin??[])result=mergeConfig(JSON.stringify(result),plugin);
 result.mcp={...result.mcp,...managed.mcp};
 process.stdout.write(JSON.stringify(result));
}catch{process.stderr.write('AgentDockConfigMergeFailed\n');process.exitCode=1;}
