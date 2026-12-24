// A bridge that lets the app in, starts an agent and then never reacts again.
import { spawn } from 'node:child_process'
import { createServer } from 'node:net'
import { fileURLToPath } from 'node:url'

const fakeAgent = fileURLToPath(new URL('./fakeClaude.mjs', import.meta.url))

const server = createServer(socket => {
  socket.on('error', () => {})
  socket.once('data', () => {
    socket.write('{"ok":true,"authenticated":true}\n')
    spawn(process.execPath, [fakeAgent], { stdio: ['pipe', 'ignore', 'ignore'], windowsHide: true })
  })
})
server.listen(0, '127.0.0.1', () => {
  const pid = Number(process.env.FAKE_BRIDGE_PID ?? process.pid)
  process.stdout.write(`${JSON.stringify({ ready: true, pid, port: server.address().port, token: 'fake' })}\n`)
})

// Only cleans up after a failed test.
setTimeout(() => process.exit(1), 60_000)
