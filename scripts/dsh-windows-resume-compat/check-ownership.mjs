import { spawn } from 'node:child_process'
import { mkdtempSync, mkdirSync, writeFileSync, readFileSync, copyFileSync, rmSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join, resolve, dirname } from 'node:path'
import { fileURLToPath } from 'node:url'
import assert from 'node:assert/strict'
const root = mkdtempSync(join(tmpdir(), 'dsh-check-ownership-'))
const actual = resolve(process.argv[2])
const sentinel = join(root, 'resume-process-compat-check.mjs')
const value = 'Existing user file must remain byte-for-byte unchanged.\n'
const env = Object.fromEntries(Object.entries(process.env).filter(([key]) => !/key|token|password|secret|credential/i.test(key)))
Object.assign(env, { DSH_HOME: root, DSH_TELEMETRY_DISABLED: '1' })
try {
  mkdirSync(join(root, 'apps/cli/lib/types'), { recursive: true })
  writeFileSync(join(root, 'package.json'), '{"type":"module"}')
  writeFileSync(sentinel, value)
  copyFileSync(join(actual, 'apps/cli/lib/types/resume-process.js'), join(root, 'apps/cli/lib/types/resume-process.js'))
  const check = join(dirname(fileURLToPath(import.meta.url)), 'check.mjs')
  const run = () => new Promise((resolveRun, reject) => {
    const child = spawn(process.execPath, [check, root], { env, stdio: ['ignore', 'pipe', 'pipe'] })
    let output = ''
    child.stdout.on('data', data => { output += data })
    child.stderr.on('data', data => { output += data })
    child.on('error', reject)
    child.on('exit', code => code === 0 ? resolveRun(output) : reject(new Error(output)))
  })
  const settled = await Promise.allSettled([run(), run()])
  for (const result of settled) if (result.status === 'rejected') throw result.reason
  const results = settled.map(result => result.value)
  assert.equal(readFileSync(sentinel, 'utf8'), value)
  assert(results.every(output => output.includes('PASS actual A -> B -> C')))
  console.log('PASS two concurrent check.mjs runs on the same source root; preexisting same-named user file preserved')
} finally { rmSync(root, { recursive: true, force: true }) }
