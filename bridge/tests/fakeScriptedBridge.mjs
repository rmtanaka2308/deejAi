// A bridge without agents. FAKE_BRIDGE_SCRIPT (JSON) says what each request gets, by op and in the order that they
// come: { "prompt": [[step, step], [step]] }. A request without steps of its own gets the usual answer. The steps:
//   { reply: {...} }           answers the request; {} is the usual answer
//   { event: {...}, start: 0 } an event of the conversation that the first start opened; without `start`, the last
//   { raw: {...} }             a line as it is
//   { until: 'stop' }          waits until this op arrives
//   { ms: 100 }                waits this long
//   { exit: true }             ends the bridge on the spot
// `readyAfterMs` in the script is how long it takes to say that it is ready.
// It writes what happens to FAKE_BRIDGE_LOG, one JSON per line.
import { appendFileSync } from 'node:fs'
import { createServer } from 'node:net'
import { createInterface } from 'node:readline'
import { setTimeout as sleep } from 'node:timers/promises'

const { readyAfterMs = 0, ...script } = JSON.parse(process.env.FAKE_BRIDGE_SCRIPT)
const note = what => appendFileSync(process.env.FAKE_BRIDGE_LOG, `${JSON.stringify({ pid: process.pid, ...what })}\n`)
const leave = () => {
  note({ op: 'left' })
  process.exit(0)
}

// The id of a start is the name of the conversation that it opens.
const starts = []
const seen = new Set()
const waiting = []

function usualAnswer({ op, agent }) {
  if (op === 'status') return { status: { agent, available: true, loggedIn: true } }
  if (op === 'models') return { models: [] }
  return op === 'start' ? { agent } : {}
}

const server = createServer(socket => {
  const say = payload => socket.write(`${JSON.stringify(payload)}\n`)
  socket.on('error', () => {})
  socket.on('close', leave)

  async function handle(request) {
    const { op, id } = request
    const usual = op === 'stop' ? [{ event: { type: 'stopped', reason: 'requested' } }, { reply: {} }] : [{ reply: {} }]
    for (const step of script[op]?.shift() ?? usual) {
      if (step.reply) {
        note({ op: 'answered', to: op, id })
        say({ id, ok: true, ...usualAnswer(request), ...step.reply })
      }
      if (step.event) say({ session: starts.at(step.start ?? -1), event: step.event })
      if (step.raw) say(step.raw)
      if (step.until && !seen.has(step.until)) {
        await new Promise(resume => waiting.push({ op: step.until, resume }))
      }
      if (step.ms) await sleep(step.ms)
      if (step.exit) leave()
    }
  }

  createInterface({ input: socket, crlfDelay: Infinity }).on('line', line => {
    const request = JSON.parse(line)
    const { op, id } = request
    if (op === 'auth') return void say({ ok: true, authenticated: true })
    if (op === 'ping') return void say({ id, ok: true, pong: true })
    if (op === 'shutdown') return leave()
    note(request)
    if (op === 'start') starts.push(id)
    seen.add(op)
    for (const wait of waiting) if (wait.op === op) wait.resume()
    void handle(request)
  })
})
server.listen(0, '127.0.0.1', () => {
  // Only whether it came, so that not even a fake key is written.
  note({ op: 'opened', hasOpenRouterKey: process.env.OPENROUTER_API_KEY === 'fake-openrouter-key' })
  const line = JSON.stringify({ ready: true, pid: process.pid, port: server.address().port, token: 'fake' })
  setTimeout(() => process.stdout.write(`${line}\n`), readyAfterMs)
})

// Only cleans up after a failed test.
setTimeout(() => process.exit(1), 60_000)
