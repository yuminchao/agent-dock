import { readFileSync, writeFileSync, existsSync } from 'node:fs'
import { resolve, dirname } from 'node:path'
import { fileURLToPath } from 'node:url'
import { createHash } from 'node:crypto'
const here = dirname(fileURLToPath(import.meta.url))
const manifest = JSON.parse(readFileSync(resolve(here, 'manifest.json'), 'utf8'))
if (!process.argv[2]) throw new Error('Usage: node apply.mjs <fixed upstream source root>')
const root = resolve(process.argv[2])
const digest = bytes => createHash('sha256').update(bytes.toString().replace(/\r\n/g, '\n')).digest('hex')
// Validate all inputs before mutating anything; accepts already-applied sources.
const writes = manifest.files.map(row => {
  const target = resolve(root, row.target)
  const replacement = readFileSync(resolve(here, row.file))
  if (digest(replacement) !== row.patchedSha256LF) throw new Error(`Corrupt overlay: ${row.file}`)
  const current = existsSync(target) ? digest(readFileSync(target)) : null
  if (current !== row.originalSha256LF && current !== row.patchedSha256LF) throw new Error(`Unexpected upstream contents: ${row.target}; expected pin ${manifest.revision}`)
  return { target, replacement }
})
for (const { target, replacement } of writes) writeFileSync(target, replacement)
console.log(`Applied Windows resume compatibility overlay for ${manifest.revision}`)
