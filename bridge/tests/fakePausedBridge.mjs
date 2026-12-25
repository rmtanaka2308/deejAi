// A bridge that lets the app in and then stops reading. When the file in FAKE_BRIDGE_RESUME appears it
// goes on, and answers each line with its id and whether it arrived whole.
import { existsSync } from 'node:fs'
import { createServer } from 'node:net'
import { createInterface } from 'node:readline'

function check(line) {
  try {
    const { id, size, text } = JSON.parse(line)
    return { received: id, whole: text === String.fromCharCode(97 + id).repeat(size) }
  } catch {
    return { received: -1, whole: false }
  }
}

const server = createServer(socket => {
  const say = payload => socket.write(`${JSON.stringify(payload)}\n`)
  socket.on('error', () => {})
  socket.once('data', () => {
    socket.pause()
    say({ ok: true, authenticated: true })
    say({ pid: process.pid })
    const timer = setInterval(() => {
      if (!existsSync(process.env.FAKE_BRIDGE_RESUME)) return
      clearInterval(timer)
      createInterface({ input: socket, crlfDelay: Infinity }).on('line', line => say(check(line)))
    }, 10)
  })
})
server.listen(0, '127.0.0.1', () => {
  process.stdout.write(
    `${JSON.stringify({ ready: true, pid: process.pid, port: server.address().port, token: 'fake' })}\n`
  )
})

// Only cleans up after a failed test. It also frees an app that waits for this bridge to read.
setTimeout(() => process.exit(1), 20_000)
