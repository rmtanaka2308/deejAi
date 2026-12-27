import { randomBytes } from 'node:crypto'
import { createServer, type Socket } from 'node:net'
import { createInterface } from 'node:readline'
import { AgentFailure, bridgeRequestFailedError, noConversationError } from './errors.ts'
import { checkAgentStatus, listAgentModels, startAgentSession } from './index.ts'
import { removeLeftoverFolders } from './sessionFolder.ts'
import type {
  AgentCommandOptions,
  AgentKind,
  AgentSession,
  BridgeEvent,
  Effort,
  McpServerTarget,
} from './types.ts'

type WorkerRequest =
  | { id?: string; op: 'ping' }
  | { id?: string; op: 'status'; agent: AgentKind; options?: AgentCommandOptions }
  | { id?: string; op: 'models'; agent: AgentKind; options?: AgentCommandOptions }
  | {
      id?: string
      op: 'start'
      agent: AgentKind
      mcp: McpServerTarget
      projectDir?: string
      options?: AgentCommandOptions
    }
  | { id?: string; op: 'prompt'; text: string; model?: string; effort?: Effort }
  | { id?: string; op: 'interrupt' }
  | { id?: string; op: 'stop' }
  | { id?: string; op: 'shutdown' }

let activeSession: AgentSession | null = null
let shuttingDown = false

async function stopActiveSession() {
  const session = activeSession
  activeSession = null
  if (session) {
    await session.stop().catch(() => {})
  }
}

// On Linux the app starts the bridge as the leader of its own process group (BridgeProcess.cpp), and what
// the agent started stays in that group, so the last act of the bridge is to end all of it. A process
// that left the group escapes this. Windows needs nothing here: the app holds a Job Object.
function leave(): never {
  if (process.platform !== 'win32') {
    try {
      process.kill(-process.pid, 'SIGKILL')
    } catch {
      // Not a group leader: a person or a test started the bridge directly.
    }
  }
  process.exit(0)
}

function createDispatcher(sendLine: (payload: Record<string, unknown>) => void, onShutdown: () => void) {
  return async (rawLine: string) => {
    const trimmed = rawLine.trim()
    if (!trimmed) return

    let req: WorkerRequest
    try {
      req = JSON.parse(trimmed) as WorkerRequest
    } catch {
      sendLine({
        ok: false,
        error: {
          code: 'agent_error',
          message: 'Pedido JSON inválido enviado para a ponte de agentes.',
          hint: 'Tente novamente.',
        },
      })
      return
    }

    const id = req.id
    try {
      if (req.op === 'ping') {
        sendLine({ id, ok: true, pong: true })
        return
      }
      if (req.op === 'status') {
        const status = await checkAgentStatus(req.agent, req.options)
        sendLine({ id, ok: true, status })
        return
      }
      if (req.op === 'models') {
        const models = await listAgentModels(req.agent, req.options)
        sendLine({ id, ok: true, models })
        return
      }
      if (req.op === 'start') {
        await stopActiveSession()
        activeSession = await startAgentSession({
          agent: req.agent,
          mcp: req.mcp,
          projectDir: req.projectDir,
          ...req.options,
          onEvent: (event: BridgeEvent) => {
            // Tells an event that comes late from those of the next conversation.
            sendLine({ session: id, event })
          },
        })
        sendLine({ id, ok: true, agent: activeSession.agent })
        return
      }
      if (req.op === 'prompt') {
        if (!activeSession) throw new AgentFailure(noConversationError())
        await activeSession.sendPrompt(req.text, { model: req.model, effort: req.effort })
        sendLine({ id, ok: true })
        return
      }
      if (req.op === 'interrupt') {
        if (activeSession) await activeSession.interrupt()
        sendLine({ id, ok: true })
        return
      }
      if (req.op === 'stop') {
        await stopActiveSession()
        sendLine({ id, ok: true })
        return
      }
      if (req.op === 'shutdown') {
        shuttingDown = true
        await stopActiveSession()
        sendLine({ id, ok: true })
        onShutdown()
        return
      }
      sendLine({
        id,
        ok: false,
        error: {
          code: 'agent_error',
          message: 'Operação desconhecida na ponte de agentes.',
          hint: 'Atualize o aplicativo ou tente novamente.',
        },
      })
    } catch (error) {
      sendLine({
        id,
        ok: false,
        error: error instanceof AgentFailure ? error.agentError : bridgeRequestFailedError(),
      })
    }
  }
}

function startStdioWorker() {
  const sendLine = (payload: Record<string, unknown>) => {
    if (!process.stdout.destroyed) {
      process.stdout.write(`${JSON.stringify(payload)}\n`)
    }
  }
  const rl = createInterface({ input: process.stdin, crlfDelay: Infinity })
  const handleLine = createDispatcher(sendLine, () => {
    rl.close()
    leave()
  })
  rl.on('line', (line: string) => {
    void handleLine(line)
  })
  rl.once('close', () => {
    if (shuttingDown) return
    shuttingDown = true
    void stopActiveSession().finally(leave)
  })
  sendLine({ ready: true, pid: process.pid })
}

// The app connects as soon as the bridge says it is ready. If it crashed in between, nobody else would
// end the bridge.
function hostTimeoutMs(): number {
  const index = process.argv.indexOf('--host-timeout-ms')
  return index >= 0 ? Number(process.argv[index + 1]) : 15_000
}

function startLoopbackTcpWorker() {
  const token = randomBytes(16).toString('hex')
  let activeClient: Socket | null = null
  // Unauthenticated sockets are tracked so shutdown does not wait for their auth timers.
  const pendingAuth = new Set<Socket>()

  const server = createServer((socket: Socket) => {
    // Accept only a single authenticated local host connection. Any local process can
    // reach the port, so a connection only takes the slot after it proves the token.
    if (activeClient) {
      socket.destroy()
      return
    }
    pendingAuth.add(socket)
    let authenticated = false
    const authTimer = setTimeout(() => {
      if (!authenticated) socket.destroy()
    }, 5000)

    const sendLine = (payload: Record<string, unknown>) => {
      if (!socket.destroyed) {
        socket.write(`${JSON.stringify(payload)}\n`)
      }
    }
    const rl = createInterface({ input: socket, crlfDelay: Infinity })
    // Reports the errors of the socket again. With nobody listening, a cut connection would end the bridge
    // on the spot, before the cleanup below.
    rl.on('error', () => {})
    const handleLine = createDispatcher(sendLine, () => {
      rl.close()
      socket.end()
      closeServerAndExit()
    })

    rl.on('line', (line: string) => {
      if (!authenticated) {
        try {
          const auth = JSON.parse(line.trim()) as { op?: string; token?: string }
          if (auth.op === 'auth' && auth.token === token && !activeClient) {
            authenticated = true
            activeClient = socket
            pendingAuth.delete(socket)
            clearTimeout(authTimer)
            clearTimeout(hostTimer)
            sendLine({ ok: true, authenticated: true })
            return
          }
        } catch {
          // Invalid auth payload closes the connection below.
        }
        sendLine({ ok: false, error: { code: 'isolation_rejected', message: 'Token inválido.' } })
        socket.destroy()
        return
      }
      void handleLine(line)
    })

    socket.once('close', () => {
      pendingAuth.delete(socket)
      clearTimeout(authTimer)
      rl.close()
      // A rejected or abandoned connection must not stop the bridge for the real host.
      if (!authenticated) return
      if (shuttingDown) return
      shuttingDown = true
      void stopActiveSession().finally(() => {
        closeServerAndExit()
      })
    })
    socket.on('error', () => {
      // Close event handles cleanup.
    })
  })

  // net.Server.close waits for open connections, so an idle unauthenticated socket would
  // hold the exit until its auth timer fires; destroy them first.
  const closeServerAndExit = () => {
    for (const pending of pendingAuth) pending.destroy()
    server.close(leave)
  }

  const hostTimer = setTimeout(closeServerAndExit, hostTimeoutMs())

  server.listen(0, '127.0.0.1', () => {
    const addr = server.address()
    if (!addr || typeof addr === 'string') {
      process.exit(1)
    }
    process.stdout.write(`${JSON.stringify({ ready: true, pid: process.pid, port: addr.port, token })}\n`)
  })
}

process.on('SIGTERM', () => {
  if (shuttingDown) return
  shuttingDown = true
  void stopActiveSession().finally(leave)
})

if (process.argv.includes('--tcp')) {
  startLoopbackTcpWorker()
} else {
  startStdioWorker()
}
// After the ready line, so that the app never waits for it.
setImmediate(removeLeftoverFolders)
