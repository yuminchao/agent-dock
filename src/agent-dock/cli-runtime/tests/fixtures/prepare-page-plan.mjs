import fs from 'node:fs/promises';
import path from 'node:path';
import {createOwnedPlan} from '../../common/resources.mjs';
const root=process.argv[2];
const request={operation:'prepare-new',requestId:'op',client:{kind:'codex',configuredPath:process.execPath},scope:{workspaceId:'w',agentId:'a',projectPath:root},session:{appSessionId:'s'},instance:{id:'i',generation:1},privateResourceDirectory:path.join(root,'private')};
const body=process.argv[3]==='quick'?'process.exit(23)':'process.stdout.write("PAGE_CLI_READY\\n");setInterval(()=>{},1000)';
const plan=await createOwnedPlan(request,{version:'fixture',resolvedExecutable:process.execPath,argv:['-e',body],cwd:root,mode:'new',allowedEnvironmentChanges:{}});
await fs.writeFile(path.join(root,'plan-id.txt'),plan.launchPlanId);
