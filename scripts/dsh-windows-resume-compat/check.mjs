import { spawnSync } from 'node:child_process'
import { mkdtempSync, writeFileSync, rmSync, readFileSync, existsSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join, resolve } from 'node:path'
import { pathToFileURL } from 'node:url'
import assert from 'node:assert/strict'
const sourceRoot = resolve(process.argv[2])
const home = mkdtempSync(join(tmpdir(), 'dsh-resume-unit-'))
const env = Object.fromEntries(Object.entries(process.env).filter(([key]) => !/key|token|password|secret|credential/i.test(key)))
Object.assign(env, { DSH_HOME: home, DSH_TELEMETRY_DISABLED: '1', RESUME_TEST_SENTINEL: 'value with spaces & shell chars' })
const moduleUrl = pathToFileURL(join(sourceRoot, 'apps/cli/lib/types/resume-process.js')).href
const runner = join(home, 'resume-process-compat-check.mjs')
function run(body) {
  writeFileSync(runner, `import { spawnResumeProcess } from ${JSON.stringify(moduleUrl)};\n${body}`)
  return spawnSync(process.execPath, [runner], { cwd: home, env, encoding: 'utf8', timeout: 15000 })
}
try {
  const args = ['space value', '&echo dangerous', 'a"b', '尾部\\']
  const child = `console.log(JSON.stringify({args:process.argv.slice(1),cwd:process.cwd(),sentinel:process.env.RESUME_TEST_SENTINEL}));process.exit(37)`
  const result = run(`await spawnResumeProcess(process.execPath, ['-e', ${JSON.stringify(child)}, '--', ...${JSON.stringify(args)}])`)
  assert.equal(result.status, 37, result.stderr)
  const data = JSON.parse(result.stdout.trim())
  assert.deepEqual(data.args, args)
  assert.equal(data.cwd, home)
  assert.equal(data.sentinel, env.RESUME_TEST_SENTINEL)
  console.log('PASS exit 37, exact argv, cwd and environment; shell metacharacters remain literal')
  const missing = run(`try { await spawnResumeProcess('Z:/nonexistent-dsh-node.exe', []) } catch(e) { console.log(e.code); process.exit(19) }`)
  assert.equal(missing.status, 19, missing.stderr)
  assert.match(missing.stdout, /ENOENT/)
  console.log('PASS failed launch rejects ENOENT to caller')
  const interrupt = run(`setTimeout(() => process.emit('SIGINT'), 100); await spawnResumeProcess(process.execPath, ['-e', 'setTimeout(()=>process.exit(130),400)'])`)
  assert.equal(interrupt.status, 130, interrupt.stderr)
  console.log('PASS parent SIGINT does not preempt child cleanup; child cancellation exit 130 preserved')
  const terminate = run(`setTimeout(() => process.emit('SIGTERM'), 300); await spawnResumeProcess(process.execPath, ['-e', 'setInterval(()=>{},1000)'])`)
  assert.equal(terminate.status, 143, terminate.stderr)
  console.log('PASS parent SIGTERM terminates active child and preserves platform exit status')
  if (process.platform === 'win32') {
    const bFile = join(home, 'b.pid'), cFile = join(home, 'c.pid')
    const c = `require('node:fs').writeFileSync(${JSON.stringify(cFile)}, String(process.pid));setInterval(()=>{},1000)`
    const b = `import {writeFileSync} from 'node:fs';import {spawnResumeProcess} from ${JSON.stringify(moduleUrl)};writeFileSync(${JSON.stringify(bFile)},String(process.pid));await spawnResumeProcess(process.execPath,['-e',${JSON.stringify(c)}])`
    let ownedPids = []
    try {
      const tree = run(`import {existsSync} from 'node:fs';const timer=setInterval(()=>{if(existsSync(${JSON.stringify(cFile)})){clearInterval(timer);process.emit('SIGTERM')}},25);await spawnResumeProcess(process.execPath,['--input-type=module','-e',${JSON.stringify(b)}])`)
      ownedPids = [bFile, cFile].filter(existsSync).map(file => Number(readFileSync(file, 'utf8')))
      assert.equal(ownedPids.length, 2, 'both descendant processes must actually start')
      assert.equal(tree.status, 143, tree.stderr)
      for (const pid of ownedPids) {
        assert.throws(() => process.kill(pid, 0), { code: 'ESRCH' }, `owned descendant ${pid} must be gone`)
      }
      console.log('PASS actual A -> B -> C resume tree terminated; both owned descendants gone before A exits')
    } finally {
      // 仅清理本测试独立目录中记录的实际后代 PID，不扫描或终止其他用户进程。
      ownedPids = [bFile, cFile].filter(existsSync).map(file => Number(readFileSync(file, 'utf8')))
      for (const pid of ownedPids) {
        try { process.kill(pid, 0) } catch (error) { if (error.code === 'ESRCH') continue; throw error }
        spawnSync(join(process.env.SystemRoot, 'System32', 'taskkill.exe'), ['/PID', String(pid), '/T', '/F'], { shell: false, stdio: 'ignore' })
      }
    }
  }

} finally { rmSync(runner, { force: true }); rmSync(home, { recursive: true, force: true }) }
