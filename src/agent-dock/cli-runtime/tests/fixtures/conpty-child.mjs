import fs from 'node:fs';
import {spawn} from 'node:child_process';
if (process.argv[2]==='grandchild') {setInterval(()=>{},1000);} else {
  const mode=process.argv[2];
  if(mode==='close') spawn(process.execPath,[import.meta.filename,'grandchild'],{stdio:'inherit'});
  fs.writeFileSync(process.env.FIXTURE_METADATA,JSON.stringify({pid:process.pid,ppid:process.ppid,tty:[process.stdin.isTTY,process.stdout.isTTY,process.stderr.isTTY],argv:process.argv.slice(3),cwd:process.cwd(),env:process.env.FIXTURE_VALUE}));
  process.stdin.setRawMode(true);
  process.stdout.write('FIXTURE_READY\r\n');
  process.stdin.once('data',bytes=>{
    fs.writeFileSync(process.env.FIXTURE_METADATA+'.input',JSON.stringify([...bytes]));
    process.stdout.write('CLI_OUTPUT_中文\r\n');
    if(mode==='quick')process.exit(23);
  });
  if(mode==='close')setInterval(()=>{},1000);
}
