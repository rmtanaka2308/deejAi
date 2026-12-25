// A bridge that reads everything but only says what FAKE_BRIDGE_BEHAVIOUR (JSON) asks for:
//   ready: false        never says that it is ready
//   readyAfterMs        how long it takes to say so
//   auth: false         takes the connection and never answers the token
//   reads: false        stops reading once the app is in
//   answer              what a ping gets: "pong" (default), "other" (another line) or "nothing"
//   firstAnswerAfterMs  how long the first of those answers takes
// It writes what happens to FAKE_BRIDGE_LOG, one JSON per line, because saying it would break the silence.
// It never leaves by itself when the app asks or disconnects.
import { appendFileSync } from 'node:fs'
import { createServer } from 'node:net'
import { createInterface } from 'node:readline'

const {
  ready = true,
  readyAfterMs = 0,
  auth = true,
  reads = true,
  answer = 'pong',
  firstAnswerAfterMs = 0,
} = JSON.parse(process.env.FAKE_BRIDGE_BEHAVIOUR)
const note = what => appendFileSync(process.env.FAKE_BRIDGE_LOG, `${JSON.stringify({ pid: process.pid, ...what })}\n`)

let pings = 0
const server = createServer(socket => {
  const say = payload => socket.write(`${JSON.stringify(payload)}\n`)
  socket.on('error', () => {})
  createInterface({ input: socket, crlfDelay: Infinity }).on('line', line => {
    const { op, id } = JSON.parse(line)
    note({ op, id })
    if (op === 'auth' && auth) {
      say({ ok: true, authenticated: true })
      say({ hello: process.pid })
      if (!reads) socket.pause()
    }
    if (op !== 'ping' || answer === 'nothing') return
    const reply = answer === 'other' ? { other: true } : { id, ok: true, pong: true }
    setTimeout(say, pings++ === 0 ? firstAnswerAfterMs : 0, reply)
  })
})
server.listen(0, '127.0.0.1', () => {
  note({ op: 'started' })
  if (!ready) return
  const line = JSON.stringify({ ready: true, pid: process.pid, port: server.address().port, token: 'fake' })
  setTimeout(() => process.stdout.write(`${line}\n`), readyAfterMs)
})

// Only cleans up after a failed test.
setTimeout(() => process.exit(1), 30_000)
