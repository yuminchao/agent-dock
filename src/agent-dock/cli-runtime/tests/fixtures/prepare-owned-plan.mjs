import {createOwnedPlan} from '../../common/resources.mjs';
let input='';for await(const chunk of process.stdin)input+=chunk;
const request=JSON.parse(input);
const resume=request.operation==='prepare-resume';
const generated=!resume&&request.client.kind==='claude-code';
const launch={version:'fixture',resolvedExecutable:process.execPath,argv:[],cwd:request.scope.projectPath,mode:resume?'resume':'new',allowedEnvironmentChanges:{}};
if(resume)launch.expectedNativeSessionId=request.session.nativeSessionId;
if(generated){launch.expectedNativeSessionId='11111111-2222-4333-8444-555555555555';launch.nativeIdentityOrigin='generated';}
const plan=await createOwnedPlan(request,launch);
const {client,privateResourceDirectory,hostIntegration,...wire}=request;
process.stdout.write(JSON.stringify({...wire,ok:true,result:{launchPlanId:plan.launchPlanId,configuredPath:client.configuredPath,resolvedExecutable:process.execPath,version:'fixture'}}));
