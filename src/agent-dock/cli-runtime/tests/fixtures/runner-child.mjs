const chunks=[];
for await (const chunk of process.stdin) chunks.push(chunk);
await new Promise(resolve=>setTimeout(resolve,Number(process.env.RUNNER_DELAY ?? 0)));
const keys=Object.keys(process.env);
process.stdout.write(JSON.stringify({input:[...Buffer.concat(chunks)],argv:process.argv.slice(2),cwd:process.cwd(),empty:process.env.RUNNER_EMPTY,replace:process.env.runner_replace,removed:keys.some(key=>key.toUpperCase()==='RUNNER_REMOVE')}));
process.exitCode=23;
