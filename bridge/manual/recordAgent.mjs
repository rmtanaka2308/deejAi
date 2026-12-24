// Stands between the bridge and the real agent and keeps what the agent says, which the bridge hides.
// Usage: node recordAgent.mjs <real program> <its options>, with DEEJAI_RECORD_TO naming the file.
// The file may hold identifiers of the account: it is for reading on this computer only.
import { spawn } from 'node:child_process'
import { appendFileSync } from 'node:fs'
import { createInterface } from 'node:readline'

const [program, ...options] = process.argv.slice(2)
const { DEEJAI_RECORD_TO: file, ...env } = process.env
const agent = spawn(program, options, { env, stdio: ['pipe', 'pipe', 'inherit'], windowsHide: true })
process.stdin.pipe(agent.stdin)
agent.stdin.on('error', () => {})
createInterface({ input: agent.stdout, crlfDelay: Infinity }).on('line', line => {
  if (options.includes('--print') || options.includes('app-server')) {
    appendFileSync(file, `${JSON.stringify({ at: Date.now(), line })}\n`)
  }
  process.stdout.write(`${line}\n`)
})
agent.on('close', code => process.exit(code ?? 1))
