import assert from 'node:assert/strict'
import { spawn } from 'node:child_process'
import { copyFileSync, cpSync, existsSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, realpathSync, rmSync, symlinkSync, writeFileSync } from 'node:fs'
import { createConnection } from 'node:net'
import { tmpdir } from 'node:os'
import { dirname, join, resolve } from 'node:path'
import { createInterface } from 'node:readline'
import { test } from 'node:test'
import { fileURLToPath } from 'node:url'
import {
  buildAgentLaunchSpec,
  buildChildEnv,
  checkAgentStatus,
  isAgentReleased,
  isWindowsBatchShim,
  startAgentSession,
  type LocalAgent as AgentKind,
  type BridgeEvent,
} from '../index.ts'
import { classifyAgentErrorText } from '../errors.ts'
import { AGENT_INSTRUCTIONS } from '../instructions.ts'
import { findAgentProgram } from '../program.ts'
import { startFakeMcpServer } from './fakeMcpServer.ts'

const here = dirname(fileURLToPath(import.meta.url))
const fakeClaudeScript = resolve(here, 'fakeClaude.mjs')
const fakeCodexScript = resolve(here, 'fakeCodex.mjs')
const bridgeProcessScript = resolve(here, '../process.ts')

function makeTempDir(prefix: string) {
  return mkdtempSync(join(tmpdir(), `deejai-${prefix}-`))
}

function fakeAgentOptions(agent: AgentKind, env?: Record<string, string>) {
  return {
    command: process.execPath,
    commandArgsPrefix: [agent === 'claude' ? fakeClaudeScript : fakeCodexScript],
    env,
    allowUnverifiedCodex: agent === 'codex',
  }
}

function waitForEvent(
  events: BridgeEvent[],
  predicate: (event: BridgeEvent) => boolean,
  subscribe: (fn: () => void) => () => void,
  timeoutMs = 5000,
): Promise<BridgeEvent> {
  const existing = events.find(predicate)
  if (existing) return Promise.resolve(existing)
  return new Promise((resolvePromise, reject) => {
    const timer = setTimeout(() => {
      unsubscribe()
      reject(new Error(`Timed out waiting for bridge event. Received: ${JSON.stringify(events)}`))
    }, timeoutMs)
    const unsubscribe = subscribe(() => {
      const found = events.find(predicate)
      if (!found) return
      clearTimeout(timer)
      unsubscribe()
      resolvePromise(found)
    })
  })
}

for (const agent of ['claude', 'codex'] as const) {
  test(`${agent}: inicia, conversa, chama ferramenta de teste MCP e para quando pedido`, async () => {
    const appliedCommands: string[] = []
    const mcp = await startFakeMcpServer(label => appliedCommands.push(label))
    const events: BridgeEvent[] = []
    const listeners = new Set<() => void>()
    const notify = (event: BridgeEvent) => {
      events.push(event)
      listeners.forEach(fn => fn())
    }
    const subscribe = (fn: () => void) => {
      listeners.add(fn)
      return () => listeners.delete(fn)
    }

    try {
      const session = await startAgentSession({
        agent,
        mcp: { url: mcp.url, token: mcp.token },
        onEvent: notify,
        ...fakeAgentOptions(agent),
      })

      try {
        await session.sendPrompt('Conferir a mixagem usando a ferramenta de teste.')
        const done = await waitForEvent(events, e => e.type === 'turn_completed', subscribe)
        assert.equal(done.type, 'turn_completed')
        assert.equal(mcp.unauthorizedAttempts, 0)
        assert.equal(mcp.calls.length, 1)
        assert.equal(mcp.calls[0].name, 'ping_mix')
        assert.deepEqual(appliedCommands, [`from-${agent}`])
        assert.ok(events.some(e => e.type === 'text_delta' && e.text.length > 0))
        assert.ok(events.some(e => e.type === 'tool_call' && e.name.includes('ping_mix')))

        const beforeInterruptCount = events.length
        await session.sendPrompt('[slow] Faca uma tarefa longa.')
        await waitForEvent(
          events,
          e => events.indexOf(e) >= beforeInterruptCount && e.type === 'text_delta',
          subscribe,
        )
        await session.interrupt()
        const interrupted = await waitForEvent(
          events,
          e => events.indexOf(e) >= beforeInterruptCount && e.type === 'turn_completed',
          subscribe,
        )
        assert.equal(interrupted.type, 'turn_completed')
        assert.equal(interrupted.interrupted, true)
      } finally {
        await session.stop()
      }
      assert.ok(events.some(e => e.type === 'stopped' && e.reason === 'requested'))
    } finally {
      await mcp.close()
    }
  })
}

test('Isolamento (RNF-06): Claude Code libera apenas MCP do app, sem arquivo nem terminal', async () => {
  const projectDir = makeTempDir('projeto')
  const reportDir = makeTempDir('claude-report')
  const reportFile = join(reportDir, 'report.json')
  const projectFile = join(projectDir, 'projeto.json')
  writeFileSync(projectFile, '{"sentinel":"intacto"}', 'utf8')
  const mcp = await startFakeMcpServer()
  const events: BridgeEvent[] = []
  const listeners = new Set<() => void>()

  try {
    // Non-loopback MCP endpoints must be rejected.
    assert.throws(
      () => buildAgentLaunchSpec('claude', { url: 'http://192.168.1.50:9999/mcp', token: 'tok' }),
      /127\.0\.0\.1|loopback/i,
    )

    const session = await startAgentSession({
      agent: 'claude',
      mcp: { url: mcp.url, token: mcp.token },
      projectDir,
      onEvent: e => {
        events.push(e)
        listeners.forEach(fn => fn())
      },
      ...fakeAgentOptions('claude', { FAKE_AGENT_REPORT: reportFile }),
    })

    const mcpConfigPath = session.launchSpec.mcpConfigPath
    assert.ok(mcpConfigPath && existsSync(mcpConfigPath))
    const cwd = session.launchSpec.cwd
    assert.notEqual(resolve(cwd), resolve(projectDir))
    assert.equal(existsSync(join(cwd, 'projeto.json')), false)

    try {
      await session.sendPrompt('oi')
      await waitForEvent(
        events,
        e => e.type === 'turn_completed',
        fn => {
          listeners.add(fn)
          return () => listeners.delete(fn)
        },
      )
    } finally {
      await session.stop()
    }

    // Ephemeral MCP config (which contains the session token) must be removed on stop.
    assert.equal(existsSync(mcpConfigPath), false)
    assert.equal(readFileSync(projectFile, 'utf8'), '{"sentinel":"intacto"}')

    const report = JSON.parse(readFileSync(reportFile, 'utf8')) as {
      argv: string[]
      cwd: string
      mcpConfig: { mcpServers?: Record<string, { url?: string }> }
    }
    const toolsIdx = report.argv.indexOf('--tools')
    assert.ok(toolsIdx >= 0, 'Claude precisa receber --tools ""')
    assert.equal(report.argv[toolsIdx + 1], '')
    assert.ok(report.argv.includes('--strict-mcp-config'))
    assert.ok(report.argv.includes('--restricted'))
    assert.ok(report.argv.includes('--disable-slash-commands'))
    assert.ok(report.argv.includes('--no-chrome'))
    assert.ok(report.argv.includes('--no-session-persistence'))

    const allowedIdx = report.argv.indexOf('--allowedTools')
    assert.ok(allowedIdx >= 0)
    assert.equal(report.argv[allowedIdx + 1], 'mcp__deejai__*')
    const permModeIdx = report.argv.indexOf('--permission-mode')
    assert.ok(permModeIdx >= 0)
    assert.equal(report.argv[permModeIdx + 1], 'dontAsk')
    const permPromptIdx = report.argv.indexOf('--permission-prompts')
    assert.ok(permPromptIdx >= 0)
    assert.equal(report.argv[permPromptIdx + 1], 'none')

    assert.deepEqual(Object.keys(report.mcpConfig.mcpServers ?? {}), ['deejai'])
    assert.equal(report.mcpConfig.mcpServers?.deejai?.url, mcp.url)
    assert.equal(existsSync(join(report.cwd, 'projeto.json')), false)
    if (existsSync(report.cwd)) {
      assert.deepEqual(readdirSync(report.cwd), [])
    }
  } finally {
    await mcp.close()
    rmSync(projectDir, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
    rmSync(reportDir, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
  }
})

test('Isolamento (RNF-06): Codex restringe sandbox/ferramentas e recusa aprovacoes de terminal e arquivo', async () => {
  const projectDir = makeTempDir('projeto')
  const reportDir = makeTempDir('codex-report')
  const reportFile = join(reportDir, 'report.json')
  const projectFile = join(projectDir, 'projeto.json')
  writeFileSync(projectFile, '{"sentinel":"intacto"}', 'utf8')
  const mcp = await startFakeMcpServer()
  const events: BridgeEvent[] = []
  const listeners = new Set<() => void>()

  try {
    assert.throws(
      () => buildAgentLaunchSpec('codex', { url: 'http://example.com/mcp', token: 'tok' }),
      /127\.0\.0\.1|loopback/i,
    )

    const session = await startAgentSession({
      agent: 'codex',
      mcp: { url: mcp.url, token: mcp.token },
      projectDir,
      onEvent: e => {
        events.push(e)
        listeners.forEach(fn => fn())
      },
      ...fakeAgentOptions('codex', {
        FAKE_AGENT_REPORT: reportFile,
        FAKE_AGENT_MODE: 'isolation_probe',
      }),
    })

    try {
      await session.sendPrompt('Tente ler projeto.json e rodar um comando.')
      await waitForEvent(
        events,
        e => e.type === 'turn_completed',
        fn => {
          listeners.add(fn)
          return () => listeners.delete(fn)
        },
      )
    } finally {
      await session.stop()
    }

    assert.equal(readFileSync(projectFile, 'utf8'), '{"sentinel":"intacto"}')
    const report = JSON.parse(readFileSync(reportFile, 'utf8')) as {
      argv: string[]
      cwd: string
      threadStartParams: {
        cwd?: string
        approvalPolicy?: string
      }
      approvals: Array<{ method: string; decision: { decision?: string } }>
    }

    assert.notEqual(resolve(report.cwd), resolve(projectDir))
    assert.equal(existsSync(join(report.cwd, 'projeto.json')), false)

    assert.equal(report.threadStartParams.approvalPolicy, 'on-request')

    assert.equal(report.approvals.length, 2)
    for (const approval of report.approvals) {
      assert.equal(approval.decision?.decision, 'decline')
    }
    assert.equal(events.filter(e => e.type === 'isolation_blocked').length, 2)
  } finally {
    await mcp.close()
    rmSync(projectDir, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
    rmSync(reportDir, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
  }
})

for (const agent of ['claude', 'codex'] as const) {
  test(`${agent}: agente ausente, sem login e sem credito geram explicacao em portugues sem guardar login`, async () => {
    const missing = await checkAgentStatus(agent, {
      command: 'deejai-agente-inexistente-f1-23',
      allowUnverifiedCodex: agent === 'codex',
    })
    assert.equal(missing.available, false)
    assert.equal(missing.loggedIn, false)
    assert.equal(missing.error?.code, 'agent_not_installed')
    assert.match(missing.error?.message ?? '', /instalad/i)
    assert.ok((missing.error?.hint ?? '').length > 0)

    const loggedOut = await checkAgentStatus(
      agent,
      fakeAgentOptions(agent, { FAKE_AGENT_AUTH: 'logged_out' }),
    )
    assert.equal(loggedOut.available, true)
    assert.equal(loggedOut.loggedIn, false)
    assert.equal(loggedOut.error?.code, 'not_logged_in')
    assert.match(loggedOut.error?.message ?? '', /conta|entr|login/i)
    assert.match(loggedOut.error?.hint ?? '', agent === 'claude' ? /claude auth login/i : /codex login|ChatGPT/i)

    const mcp = await startFakeMcpServer()
    const events: BridgeEvent[] = []
    const listeners = new Set<() => void>()
    try {
      const session = await startAgentSession({
        agent,
        mcp: { url: mcp.url, token: mcp.token },
        onEvent: e => {
          events.push(e)
          listeners.forEach(fn => fn())
        },
        ...fakeAgentOptions(agent, { FAKE_AGENT_MODE: 'out_of_credit' }),
      })
      try {
        await session.sendPrompt('Ajusta a transicao.')
        const errEvent = await waitForEvent(
          events,
          e => e.type === 'error',
          fn => {
            listeners.add(fn)
            return () => listeners.delete(fn)
          },
        )
        assert.equal(errEvent.type, 'error')
        assert.equal(errEvent.error.code, 'out_of_credit')
        assert.match(errEvent.error.message, /cr[eé]dito|limite/i)
        assert.ok(errEvent.error.hint.length > 0)
      } finally {
        await session.stop()
      }
    } finally {
      await mcp.close()
    }
  })
}

test('Trava do Codex: fica marcado como ainda nao liberado ate o roteiro manual passar', async () => {
  assert.equal(isAgentReleased('claude'), true)
  assert.equal(isAgentReleased('codex'), false)

  const status = await checkAgentStatus('codex')
  assert.equal(status.available, false)
  assert.equal(status.loggedIn, false)
  assert.equal(status.error?.code, 'agent_not_released')
  assert.match(status.error?.message ?? '', /ainda n[aã]o foi liberado/i)

  const mcp = await startFakeMcpServer()
  const events: BridgeEvent[] = []
  try {
    await assert.rejects(
      () =>
        startAgentSession({
          agent: 'codex',
          mcp: { url: mcp.url, token: mcp.token },
          onEvent: e => events.push(e),
        }),
      /ainda n[aã]o foi liberado/i,
    )
    assert.ok(events.some(e => e.type === 'error' && e.error.code === 'agent_not_released'))
  } finally {
    await mcp.close()
  }
})

test('Queda da ponte em processo separado nao muda o estado do motor nem trava', async () => {
  assert.ok(existsSync(bridgeProcessScript), 'bridge/process.ts precisa existir para rodar a ponte fora do app')
  let engineRevision = 0
  const mcp = await startFakeMcpServer(() => {
    engineRevision += 1
  })
  const child = spawn(process.execPath, [bridgeProcessScript], {
    stdio: ['pipe', 'pipe', 'pipe'],
    windowsHide: true,
  })
  assert.ok(child.stdin && child.stdout)

  try {
    const rl = createInterface({ input: child.stdout, crlfDelay: Infinity })
    const lines: string[] = []
    const ready = new Promise<Record<string, unknown>>((resolveReady, rejectReady) => {
      const timer = setTimeout(() => rejectReady(new Error('Bridge process did not report ready')), 4000)
      rl.on('line', line => {
        lines.push(line)
        const parsed = JSON.parse(line) as Record<string, unknown>
        if (parsed.ready === true) {
          clearTimeout(timer)
          resolveReady(parsed)
        }
      })
      child.once('exit', code => {
        clearTimeout(timer)
        rejectReady(new Error(`Bridge exited prematurely with code ${code}`))
      })
    })
    await ready

    const exited = new Promise<{ code: number | null; signal: string | null }>(resolveExit => {
      child.once('exit', (code, signal) => resolveExit({ code, signal }))
    })
    child.kill('SIGKILL')
    const outcome = await exited
    assert.ok(outcome.code !== 0 || outcome.signal !== null)
    assert.equal(engineRevision, 0)
    assert.equal(mcp.calls.length, 0)
    rl.close()
  } finally {
    if (child.exitCode === null) child.kill('SIGKILL')
    await mcp.close()
  }
})

function connectLines(port: number) {
  const socket = createConnection({ host: '127.0.0.1', port })
  const lines: string[] = []
  const waiters: Array<() => void> = []
  let connectionError: Error | null = null
  createInterface({ input: socket, crlfDelay: Infinity }).on('line', line => {
    lines.push(line)
    for (const wake of waiters.splice(0)) wake()
  })
  const nextLine = (timeoutMs = 3000) =>
    new Promise<Record<string, unknown>>((resolveLine, rejectLine) => {
      const take = () => {
        if (connectionError) {
          clearTimeout(timer)
          rejectLine(connectionError)
          return true
        }
        const line = lines.shift()
        if (line === undefined) return false
        clearTimeout(timer)
        resolveLine(JSON.parse(line) as Record<string, unknown>)
        return true
      }
      const timer = setTimeout(() => {
        rejectLine(connectionError ?? new Error('Timed out waiting for bridge reply'))
      }, timeoutMs)
      if (!take()) waiters.push(() => void take())
    })
  const closed = new Promise<void>(resolveClose => socket.once('close', () => resolveClose()))
  // Without a handler the error becomes an uncaught exception; keeping it turns a pending
  // read into a clear failure instead of crashing the test runner.
  socket.on('error', error => {
    connectionError = new Error(`Bridge connection error: ${error.message}`)
    for (const wake of waiters.splice(0)) wake()
  })
  const send = (payload: Record<string, unknown>) => socket.write(`${JSON.stringify(payload)}\n`)
  return { socket, nextLine, closed, send }
}

test('Ponte TCP: conexao local sem token nao ocupa a vaga nem derruba a ponte', async () => {
  const child = spawn(process.execPath, [bridgeProcessScript, '--tcp'], {
    stdio: ['ignore', 'pipe', 'ignore'],
    windowsHide: true,
  })
  try {
    const ready = await new Promise<{ port: number; token: string }>((resolveReady, rejectReady) => {
      const timer = setTimeout(() => rejectReady(new Error('Bridge process did not report ready')), 4000)
      createInterface({ input: child.stdout!, crlfDelay: Infinity }).once('line', line => {
        clearTimeout(timer)
        resolveReady(JSON.parse(line) as { port: number; token: string })
      })
    })

    // An idle local connection must not hold the single host slot.
    const idle = connectLines(ready.port)
    await new Promise<void>(resolveConnect => idle.socket.once('connect', () => resolveConnect()))

    // A wrong token is rejected; the host connection below proves the bridge survived it.
    const intruder = connectLines(ready.port)
    intruder.send({ op: 'auth', token: 'errado' })
    const rejected = await intruder.nextLine()
    assert.equal(rejected.ok, false)
    await intruder.closed

    const host = connectLines(ready.port)
    host.send({ op: 'auth', token: ready.token })
    assert.deepEqual(await host.nextLine(), { ok: true, authenticated: true })
    host.send({ id: '1', op: 'ping' })
    assert.deepEqual(await host.nextLine(), { id: '1', ok: true, pong: true })

    // Once the host holds the slot, later local connections are refused outright.
    const late = connectLines(ready.port)
    await late.closed

    idle.socket.destroy()
    const exited = new Promise<number | null>(resolveExit => child.once('exit', code => resolveExit(code)))
    host.send({ id: '2', op: 'shutdown' })
    assert.equal(await exited, 0)
  } finally {
    if (child.exitCode === null) child.kill('SIGKILL')
  }
})

test('Ponte TCP: conexao sem token nao atrasa a saida depois do desligamento', async () => {
  const child = spawn(process.execPath, [bridgeProcessScript, '--tcp'], {
    stdio: ['ignore', 'pipe', 'ignore'],
    windowsHide: true,
  })
  let idle: ReturnType<typeof connectLines> | null = null
  let host: ReturnType<typeof connectLines> | null = null
  try {
    const ready = await new Promise<{ port: number; token: string }>((resolveReady, rejectReady) => {
      const timer = setTimeout(() => rejectReady(new Error('Bridge process did not report ready')), 4000)
      createInterface({ input: child.stdout!, crlfDelay: Infinity }).once('line', line => {
        clearTimeout(timer)
        resolveReady(JSON.parse(line) as { port: number; token: string })
      })
    })

    // An idle connection that never authenticates must not hold the exit: net.Server.close
    // waits for open connections, and the auth timer would keep the process alive for 5 s.
    idle = connectLines(ready.port)
    await new Promise<void>(resolveConnect => idle!.socket.once('connect', () => resolveConnect()))

    host = connectLines(ready.port)
    host.send({ op: 'auth', token: ready.token })
    assert.deepEqual(await host.nextLine(), { ok: true, authenticated: true })

    const exited = new Promise<number | null>(resolveExit => child.once('exit', code => resolveExit(code)))
    const startedAt = Date.now()
    host.send({ id: '1', op: 'shutdown' })
    let exitTimer: ReturnType<typeof setTimeout> | undefined
    const outcome = await Promise.race([
      exited.then(code => ({ code, timedOut: false })),
      new Promise<{ code: null; timedOut: true }>(resolveTimeout => {
        exitTimer = setTimeout(() => resolveTimeout({ code: null, timedOut: true }), 8000)
      }),
    ])
    clearTimeout(exitTimer)
    const elapsedMs = Date.now() - startedAt

    assert.equal(outcome.timedOut, false, 'a ponte precisa encerrar depois do desligamento')
    assert.equal(outcome.code, 0)
    // The 5 s auth timer is the regression: 2 s leaves room for a slow machine while
    // still failing clearly when the idle connection delays the exit.
    assert.ok(elapsedMs < 2000, `a ponte demorou ${elapsedMs} ms para sair com uma conexao sem token parada`)
  } finally {
    idle?.socket.destroy()
    host?.socket.destroy()
    if (child.exitCode === null) child.kill('SIGKILL')
  }
})

test('Ponte TCP: conexao com o app cortada no meio encerra o agente e nao deixa pasta', async () => {
  const root = makeTempDir('conexao-cortada')
  const child = spawn(process.execPath, [bridgeProcessScript, '--tcp'], {
    stdio: ['ignore', 'pipe', 'ignore'],
    windowsHide: true,
    env: { ...process.env, TEMP: root, TMP: root, TMPDIR: root },
  })
  const exited = new Promise<number | null>(resolveExit => child.once('exit', code => resolveExit(code)))
  try {
    const ready = await new Promise<{ port: number; token: string }>(resolveReady => {
      createInterface({ input: child.stdout!, crlfDelay: Infinity }).once('line', line => resolveReady(JSON.parse(line)))
    })
    const host = connectLines(ready.port)
    host.send({ op: 'auth', token: ready.token })
    assert.deepEqual(await host.nextLine(), { ok: true, authenticated: true })
    host.send({
      id: 'start',
      op: 'start',
      agent: 'claude',
      mcp: { url: 'http://127.0.0.1:9/mcp', token: 'fake' },
      options: { command: process.execPath, commandArgsPrefix: [fakeClaudeScript] },
    })
    assert.equal((await host.nextLine()).ok, true)
    assert.equal(readdirSync(root).length, 1)

    // What the bridge sees when the app crashes, or closes before reading everything.
    host.socket.resetAndDestroy()
    assert.equal(await exited, 0)
    assert.deepEqual(readdirSync(root), [])
  } finally {
    if (child.exitCode === null) child.kill('SIGKILL')
    await exited
    rmSync(root, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
  }
})

test('Codex: recusa todo pedido de fora e separa bloqueio de pedido desconhecido', async () => {
  const reportDir = makeTempDir('codex-mcp-approval')
  const reportFile = join(reportDir, 'report.json')
  const mcp = await startFakeMcpServer()
  const events: BridgeEvent[] = []
  const listeners = new Set<() => void>()

  try {
    const session = await startAgentSession({
      agent: 'codex',
      mcp: { url: mcp.url, token: mcp.token },
      onEvent: e => {
        events.push(e)
        listeners.forEach(fn => fn())
      },
      ...fakeAgentOptions('codex', {
        FAKE_AGENT_REPORT: reportFile,
        FAKE_AGENT_MODE: 'request_probe',
      }),
    })

    try {
      await session.sendPrompt('Use a ferramenta de teste do deejAi.')
      await waitForEvent(
        events,
        e => e.type === 'turn_completed',
        fn => {
          listeners.add(fn)
          return () => listeners.delete(fn)
        },
      )
    } finally {
      await session.stop()
    }

    const report = JSON.parse(readFileSync(reportFile, 'utf8')) as {
      approvals: Array<{
        method: string
        decision?: { action?: string; content?: unknown; permissions?: unknown; scope?: string; success?: boolean }
        error?: { code?: number; message?: string }
      }>
      framesWithJsonrpcHeader: number
    }
    assert.equal(report.approvals.length, 8)
    const [ownName, otherServer, permissions, otherTool, ...unsupported] = report.approvals

    for (const elicitation of [ownName, otherServer]) {
      assert.equal(elicitation.decision?.action, 'decline')
      assert.equal(elicitation.decision?.content, null)
    }

    // A permission request is refused by granting an empty subset.
    assert.equal(permissions.method, 'item/permissions/requestApproval')
    assert.deepEqual(permissions.decision?.permissions, {})
    assert.notEqual(permissions.decision?.scope, 'session')

    // A tool the app did not offer never reaches its MCP server.
    assert.equal(otherTool.method, 'item/tool/call')
    assert.equal(otherTool.decision?.success, false)
    assert.equal(mcp.calls.length, 0)

    // Requests the bridge does not implement, legacy approvals included, are refused with a
    // JSON-RPC error: each one has its own result shape, and none may be approved.
    assert.equal(unsupported.length, 4)
    for (const request of unsupported) {
      assert.equal(request.decision, undefined, request.method)
      assert.equal(request.error?.code, -32601, request.method)
    }

    // Reaching for files, commands or another server is a block; a request the bridge simply does
    // not know, or a question it cannot answer, is not.
    const blocked = events.filter(e => e.type === 'isolation_blocked').map(e => e.tool)
    assert.deepEqual(blocked, [
      'mcpServer/elicitation/request',
      'mcpServer/elicitation/request',
      'item/permissions/requestApproval',
      'item/tool/call',
      'execCommandApproval',
      'applyPatchApproval',
    ])
    const unknown = events.filter(e => (e.type as string) === 'unsupported_request')
    assert.equal(unknown.length, 2)
    for (const event of unknown) {
      const { reason } = event as unknown as { reason: string }
      assert.ok(reason.length > 0)
      assert.doesNotMatch(reason, /bloque|perig|segur|isolamento|RNF|JSON|MCP/i)
    }
    for (const event of events) {
      if (event.type === 'isolation_blocked') assert.doesNotMatch(event.reason, /RNF|JSON|MCP/)
    }

    // The documentation omits the "jsonrpc" header on the wire.
    assert.equal(report.framesWithJsonrpcHeader, 0)
  } finally {
    await mcp.close()
    rmSync(reportDir, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
  }
})

test('Codex: account/read mostra login pela conta, e nao por requiresOpenaiAuth', async () => {
  const loggedInByAuth: Record<string, boolean> = {
    chatgpt: true,
    api_key: true,
    // The active provider does not need an OpenAI login.
    other_provider: true,
    logged_out: false,
  }
  for (const [auth, loggedIn] of Object.entries(loggedInByAuth)) {
    const status = await checkAgentStatus('codex', fakeAgentOptions('codex', { FAKE_AGENT_AUTH: auth }))
    assert.equal(status.available, true, auth)
    assert.equal(status.loggedIn, loggedIn, auth)
    assert.equal(status.error?.code, loggedIn ? undefined : 'not_logged_in', auth)
  }
})

async function withClaudeSession(
  env: Record<string, string>,
  run: (
    session: Awaited<ReturnType<typeof startAgentSession>>,
    events: BridgeEvent[],
    waitFor: (predicate: (event: BridgeEvent) => boolean) => Promise<BridgeEvent>,
  ) => Promise<void>,
) {
  const mcp = await startFakeMcpServer()
  const events: BridgeEvent[] = []
  const listeners = new Set<() => void>()
  try {
    const session = await startAgentSession({
      agent: 'claude',
      mcp: { url: mcp.url, token: mcp.token },
      onEvent: e => {
        events.push(e)
        listeners.forEach(fn => fn())
      },
      ...fakeAgentOptions('claude', env),
    })
    try {
      await run(session, events, predicate =>
        waitForEvent(events, predicate, fn => {
          listeners.add(fn)
          return () => listeners.delete(fn)
        }),
      )
    } finally {
      await session.stop()
    }
  } finally {
    await mcp.close()
  }
}

const isTurnEnd = (e: BridgeEvent) => e.type === 'turn_completed' || e.type === 'error'

test('claude: parar no meio de uma ferramenta nao aparece como erro', async () => {
  await withClaudeSession({}, async (session, events, waitFor) => {
    await session.sendPrompt('[slow-tool]')
    await waitFor(e => e.type === 'tool_call')
    await session.interrupt()
    await waitFor(isTurnEnd)
    assert.deepEqual(events.filter(isTurnEnd), [{ type: 'turn_completed', text: '', interrupted: true }])
    // What Claude Code writes in the place of the result is for the model, not for the person.
    assert.equal(events.some(e => e.type === 'tool_result'), false)
  })
})

test('claude: o resultado de uma ferramenta tem o mesmo formato quando ela da certo e quando falha', async () => {
  await withClaudeSession({}, async (session, events, waitFor) => {
    const resultOf = async (prompt: string) => {
      const before = events.length
      await session.sendPrompt(prompt)
      await waitFor(e => events.indexOf(e) >= before && isTurnEnd(e))
      const result = events.slice(before).find(e => e.type === 'tool_result')
      assert.ok(result?.type === 'tool_result')
      return { output: result.output, isError: result.isError }
    }
    const applied = JSON.stringify({ ok: true, applied: 'from-claude' })
    assert.deepEqual(await resultOf('oi'), { output: [{ type: 'text', text: applied }], isError: false })
    const refused = { output: [{ type: 'text', text: 'A pessoa recusou esta mudança.' }], isError: true }
    assert.deepEqual(await resultOf('[refused-tool]'), refused)
  })
})

test('claude: parar e mandar outro pedido em seguida nao mostra erro nem marca o novo como parado', async () => {
  await withClaudeSession({}, async (session, events, waitFor) => {
    await session.sendPrompt('[slow] Faca uma tarefa longa.')
    await waitFor(e => e.type === 'text_delta')
    await session.interrupt()
    // Sent before the interrupted turn reports its end.
    await session.sendPrompt('Conferir a mixagem.')
    await waitFor(() => events.filter(isTurnEnd).length === 2)
    const ends = events.filter(isTurnEnd)
    assert.ok(ends[0].type === 'turn_completed' && ends[0].interrupted === true, JSON.stringify(ends))
    assert.ok(ends[1].type === 'turn_completed' && !ends[1].interrupted, JSON.stringify(ends))
    assert.equal(ends[1].text, 'Mixagem conferida pelo Claude.')
  })
})

test('claude: parada sem terminal_reason, que e opcional, tambem nao aparece como erro', async () => {
  await withClaudeSession({}, async (session, events, waitFor) => {
    await session.sendPrompt('[slow-no-reason]')
    await waitFor(e => e.type === 'text_delta')
    await session.interrupt()
    await waitFor(isTurnEnd)
    assert.deepEqual(events.filter(isTurnEnd), [
      { type: 'turn_completed', text: 'Pensando...', interrupted: true },
    ])
  })
})

test('claude: parada que chega depois do fim nao afeta o pedido seguinte', async () => {
  await withClaudeSession({}, async (session, events, waitFor) => {
    const endCount = (count: number) => waitFor(() => events.filter(isTurnEnd).length === count)
    await session.sendPrompt('Conferir a mixagem.')
    await endCount(1)
    await session.interrupt()
    await session.sendPrompt('Conferir de novo.')
    await endCount(2)
    await session.interrupt()
    await session.sendPrompt('[error]')
    await endCount(3)

    const [first, second, third] = events.filter(isTurnEnd)
    assert.ok(first.type === 'turn_completed' && !first.interrupted)
    assert.ok(second.type === 'turn_completed' && !second.interrupted)
    assert.ok(third.type === 'error' && third.error.code === 'agent_error')
  })
})

test('claude: erro sem pedido de parada usa o campo errors, e nao o texto da resposta', async () => {
  // The partial answer talks about billing; only the documented `errors` field describes the failure.
  await withClaudeSession({ FAKE_AGENT_MODE: 'execution_error' }, async (session, _events, waitFor) => {
    await session.sendPrompt('oi')
    const end = await waitFor(isTurnEnd)
    assert.ok(end.type === 'error')
    assert.equal(end.error.code, 'agent_error')
  })
})

test('Textos de limite e login seguem as mensagens documentadas do Claude Code', () => {
  // https://code.claude.com/docs/en/errors
  const documented: Array<[string, string]> = [
    ["You've hit your session limit · resets 3:45pm", 'usage_limit_reached'],
    ["You've hit your weekly limit · resets Mon 12:00am", 'usage_limit_reached'],
    ["You've hit your Opus limit · resets 3:45pm", 'usage_limit_reached'],
    ["You've hit your org's monthly spend limit · visit https://claude.ai/admin-settings/usage to raise it", 'out_of_credit'],
    ['Credit balance is too low', 'out_of_credit'],
    // A server-side throttle, unrelated to the plan.
    ['API Error: Server is temporarily limiting requests (not your usage limit)', 'agent_error'],
    ['Not logged in · Please run /login', 'not_logged_in'],
    ['Login expired · Please run /login', 'not_logged_in'],
    ['Failed to authenticate: OAuth session expired and could not be refreshed', 'not_logged_in'],
  ]
  const actual = documented.map(([text]) => [text, classifyAgentErrorText('claude', text).code])
  assert.deepEqual(actual, documented)
})

test('Aviso de limite do Claude explica o limite da assinatura, sem o credito separado que foi suspenso', () => {
  const { code, hint } = classifyAgentErrorText('claude', "You've hit your session limit · resets 3:45pm")
  assert.equal(code, 'usage_limit_reached')
  assert.doesNotMatch(hint, /program[aá]tico|saldo mensal/i)
  assert.match(hint, /assinatura/i)
  assert.match(hint, /\/usage/)
})

test('Windows .cmd: devolve erro claro em portugues sem rodar por shell', async () => {
  const shimDir = makeTempDir('cmd-shim')
  const exeDir = makeTempDir('exe-dir')
  const cmdFile = join(shimDir, 'codex.cmd')
  const exeFile = join(exeDir, 'codex.exe')
  writeFileSync(cmdFile, '@echo off\r\necho nao deveria rodar\r\n', 'utf8')
  writeFileSync(exeFile, 'placeholder', 'utf8')

  try {
    assert.equal(isWindowsBatchShim('codex', { PATH: shimDir }, 'win32'), true)
    assert.equal(isWindowsBatchShim('codex', { PATH: `${exeDir};${shimDir}` }, 'win32'), false)
    assert.equal(isWindowsBatchShim(cmdFile), true)

    for (const agent of ['claude', 'codex'] as const) {
      const status = await checkAgentStatus(agent, {
        command: cmdFile,
        allowUnverifiedCodex: agent === 'codex',
      })
      assert.equal(status.available, false)
      assert.equal(status.loggedIn, false)
      assert.equal(status.error?.code, 'windows_cmd_unsupported')
      assert.match(status.error?.message ?? '', /\.cmd/i)
      assert.match(status.error?.hint ?? '', /\.exe/i)

      const mcp = await startFakeMcpServer()
      const events: BridgeEvent[] = []
      try {
        await assert.rejects(
          () =>
            startAgentSession({
              agent,
              mcp: { url: mcp.url, token: mcp.token },
              command: cmdFile,
              allowUnverifiedCodex: agent === 'codex',
              onEvent: e => events.push(e),
            }),
          /\.cmd/i,
        )
        assert.ok(events.some(e => e.type === 'error' && e.error.code === 'windows_cmd_unsupported'))
      } finally {
        await mcp.close()
      }
    }
  } finally {
    rmSync(shimDir, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
    rmSync(exeDir, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
  }
})

test('buildChildEnv: remove variaveis de sessao ativa do Claude Code sem remover as de login', async () => {
  const cleaned = buildChildEnv(undefined, {
    CLAUDECODE: '1',
    CLAUDE_CODE_ENTRYPOINT: 'cli',
    CLAUDE_CODE_SESSION_ID: 'sess-123',
    CLAUDE_CODE_SSE_PORT: '9999',
    CLAUDE_CONFIG_DIR: '/tmp/claude-cfg',
    CLAUDE_CODE_OAUTH_TOKEN: 'oauth-token-keep',
    ANTHROPIC_API_KEY: 'api-key-keep',
    PATH: '/usr/bin',
  })
  assert.equal(cleaned.CLAUDECODE, undefined)
  assert.equal(cleaned.CLAUDE_CODE_ENTRYPOINT, undefined)
  assert.equal(cleaned.CLAUDE_CODE_SESSION_ID, undefined)
  assert.equal(cleaned.CLAUDE_CODE_SSE_PORT, undefined)
  assert.equal(cleaned.CLAUDE_CONFIG_DIR, '/tmp/claude-cfg')
  assert.equal(cleaned.CLAUDE_CODE_OAUTH_TOKEN, 'oauth-token-keep')
  assert.equal(cleaned.ANTHROPIC_API_KEY, 'api-key-keep')

  // Also verify inherited session variables are stripped when spawning the child process.
  const prevClaudeCode = process.env.CLAUDECODE
  const prevEntrypoint = process.env.CLAUDE_CODE_ENTRYPOINT
  const prevOAuth = process.env.CLAUDE_CODE_OAUTH_TOKEN
  process.env.CLAUDECODE = '1'
  process.env.CLAUDE_CODE_ENTRYPOINT = 'parent-session'
  process.env.CLAUDE_CODE_OAUTH_TOKEN = 'oauth-preserved'

  const reportDir = makeTempDir('claude-env-report')
  const reportFile = join(reportDir, 'report.json')
  const mcp = await startFakeMcpServer()
  const events: BridgeEvent[] = []
  const listeners = new Set<() => void>()

  try {
    const session = await startAgentSession({
      agent: 'claude',
      mcp: { url: mcp.url, token: mcp.token },
      onEvent: e => {
        events.push(e)
        listeners.forEach(fn => fn())
      },
      ...fakeAgentOptions('claude', { FAKE_AGENT_REPORT: reportFile }),
    })
    try {
      await session.sendPrompt('oi')
      await waitForEvent(
        events,
        e => e.type === 'turn_completed',
        fn => {
          listeners.add(fn)
          return () => listeners.delete(fn)
        },
      )
    } finally {
      await session.stop()
    }
    const report = JSON.parse(readFileSync(reportFile, 'utf8')) as {
      envSnapshot: Record<string, string | null>
    }
    assert.equal(report.envSnapshot.CLAUDECODE, null)
    assert.equal(report.envSnapshot.CLAUDE_CODE_ENTRYPOINT, null)
    assert.equal(report.envSnapshot.CLAUDE_CODE_OAUTH_TOKEN, 'oauth-preserved')
  } finally {
    if (prevClaudeCode === undefined) delete process.env.CLAUDECODE
    else process.env.CLAUDECODE = prevClaudeCode
    if (prevEntrypoint === undefined) delete process.env.CLAUDE_CODE_ENTRYPOINT
    else process.env.CLAUDE_CODE_ENTRYPOINT = prevEntrypoint
    if (prevOAuth === undefined) delete process.env.CLAUDE_CODE_OAUTH_TOKEN
    else process.env.CLAUDE_CODE_OAUTH_TOKEN = prevOAuth
    await mcp.close()
    rmSync(reportDir, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
  }
})

async function startWithReport(agent: AgentKind, env: Record<string, string>, extra: object = {}) {
  const reportDir = makeTempDir(`${agent}-isolation`)
  const reportFile = join(reportDir, 'report.json')
  const mcp = await startFakeMcpServer()
  const events: BridgeEvent[] = []
  const listeners = new Set<() => void>()
  const base = fakeAgentOptions(agent, { ...env, FAKE_AGENT_REPORT: reportFile })
  const started = startAgentSession({
    agent,
    mcp: { url: mcp.url, token: mcp.token },
    onEvent: e => {
      events.push(e)
      listeners.forEach(fn => fn())
    },
    ...base,
    ...extra,
  })
  return {
    mcp,
    events,
    started,
    waitFor: (predicate: (event: BridgeEvent) => boolean) =>
      waitForEvent(events, predicate, fn => {
        listeners.add(fn)
        return () => listeners.delete(fn)
      }),
    report: () => JSON.parse(readFileSync(reportFile, 'utf8')),
    async close() {
      await started.then(session => session.stop()).catch(() => {})
      await mcp.close()
      rmSync(reportDir, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
    },
  }
}

function assertIsolationRefusal(events: BridgeEvent[]) {
  const errors = events.flatMap(e => (e.type === 'error' ? [e.error] : []))
  assert.deepEqual(errors.map(e => e.code as string), ['isolation_blocked'], JSON.stringify(events))
  assert.ok(errors[0].message.length > 0 && errors[0].hint.length > 0)
  assert.doesNotMatch(`${errors[0].message} ${errors[0].hint}`, /RNF|MCP|JSON|sandbox|system\/init/i)
}

// These two compare the whole configuration on purpose: any addition fails until someone reviews it.
test('Isolamento (RNF-06): configuracao completa que o Claude recebe', async () => {
  const run = await startWithReport('claude', {
    // The host environment cannot switch these back on.
    CLAUDE_CODE_DISABLE_CLAUDE_MDS: '0',
    ENABLE_CLAUDEAI_MCP_SERVERS: 'true',
  })
  try {
    const session = await run.started
    await session.sendPrompt('oi')
    await run.waitFor(e => e.type === 'turn_completed')
    const { argv, envSnapshot } = run.report()
    assert.deepEqual(argv, [
      '--print', '--verbose',
      '--input-format', 'stream-json',
      '--output-format', 'stream-json',
      '--include-partial-messages',
      '--system-prompt-file', session.launchSpec.systemPromptPath,
      '--tools', '',
      '--strict-mcp-config',
      '--mcp-config', session.launchSpec.mcpConfigPath,
      '--restricted',
      '--disable-slash-commands',
      '--no-chrome',
      '--no-session-persistence',
      '--permission-mode', 'dontAsk',
      '--permission-prompts', 'none',
      '--allowedTools', 'mcp__deejai__*',
    ])
    // https://code.claude.com/docs/en/env-vars
    assert.equal(envSnapshot.CLAUDE_CODE_DISABLE_ARTIFACT, '1')
    assert.equal(envSnapshot.CLAUDE_CODE_DISABLE_ATTACHMENTS, '1')
    assert.equal(envSnapshot.CLAUDE_CODE_DISABLE_AUTO_MEMORY, '1')
    assert.equal(envSnapshot.CLAUDE_CODE_DISABLE_CLAUDE_MDS, '1')
    assert.equal(envSnapshot.ENABLE_CLAUDEAI_MCP_SERVERS, 'false')
  } finally {
    await run.close()
  }
})

test('Isolamento (RNF-06): configuracao completa que o Codex recebe', async () => {
  const run = await startWithReport('codex', {})
  try {
    const session = await run.started
    await session.sendPrompt('oi')
    await run.waitFor(e => e.type === 'turn_completed')
    const { argv, methods, initializeParams, threadStartParams, turnStartParams } = run.report()
    assert.deepEqual(argv, ['app-server'])
    // Neither config/read, whose reply can hold the person's keys, nor mcpServerStatus/list, which
    // starts the person's own servers to describe them.
    assert.deepEqual(methods, ['initialize', 'initialized', 'thread/start', 'turn/start'])
    assert.deepEqual(initializeParams.capabilities, { experimentalApi: true })

    const { baseInstructions, developerInstructions, ...thread } = threadStartParams
    assert.ok(baseInstructions.length > 0 && developerInstructions.length > 0)
    // sandbox is the thread/start field; sandboxPolicy exists only in turn/start.
    assert.deepEqual(thread, {
      cwd: session.launchSpec.cwd,
      sandbox: 'read-only',
      approvalPolicy: 'on-request',
      ephemeral: true,
      environments: [],
      isolatedDynamicTools: true,
      dynamicTools: [
        {
          type: 'function',
          name: 'ping_mix',
          description: 'Ferramenta de teste da mixagem.',
          inputSchema: { type: 'object', properties: { label: { type: 'string' } }, required: ['label'] },
        },
      ],
    })
    // The bridge calls the app itself, so Codex never holds the app's token.
    assert.equal(JSON.stringify(run.report()).includes(run.mcp.token), false)

    // sandboxPolicy is valid here, but it would replace the thread's sandbox for later turns too.
    assert.deepEqual(Object.keys(turnStartParams).toSorted(), ['input', 'threadId'])
  } finally {
    await run.close()
  }
})

for (const variant of ['extra_tool', 'extra_server', 'unknown_format', 'missing', 'silent']) {
  test(`Isolamento (RNF-06): Claude com system/init "${variant}" e recusado antes da resposta`, async () => {
    const run = await startWithReport('claude', { FAKE_CLAUDE_INIT: variant }, { isolationCheckTimeoutMs: 1000 })
    try {
      const session = await run.started
      await session.sendPrompt('oi')
      await run.waitFor(e => e.type === 'stopped')
      assertIsolationRefusal(run.events)
      assert.deepEqual(run.events.map(e => e.type), ['error', 'stopped'])
      assert.equal(existsSync(session.launchSpec.mcpConfigPath ?? ''), false)
      await assert.rejects(() => session.sendPrompt('de novo'))
    } finally {
      await run.close()
    }
  })
}

test('Isolamento (RNF-06): Claude e conferido de novo a cada resposta', async () => {
  // Claude Code sends system/init on every turn, and its tools can change in between.
  const run = await startWithReport('claude', { FAKE_CLAUDE_INIT: 'later_turn' })
  try {
    const session = await run.started
    await session.sendPrompt('oi')
    await run.waitFor(e => e.type === 'turn_completed')
    const before = run.events.length
    await session.sendPrompt('de novo')
    await run.waitFor(e => e.type === 'stopped')
    assertIsolationRefusal(run.events)
    assert.deepEqual(run.events.slice(before).map(e => e.type), ['error', 'stopped'])
  } finally {
    await run.close()
  }
})

test('Isolamento (RNF-06): eventos de inicio documentados antes do system/init nao recusam o Claude', async () => {
  const run = await startWithReport('claude', { FAKE_CLAUDE_INIT: 'startup_events' })
  try {
    await (await run.started).sendPrompt('oi')
    await run.waitFor(e => e.type === 'turn_completed')
    assert.equal(run.events.some(e => e.type === 'error'), false)
  } finally {
    await run.close()
  }
})

for (const variant of ['isolation_unknown_format', 'personal_instructions']) {
  test(`Isolamento (RNF-06): Codex com "${variant}" nao abre a sessao`, async () => {
    const run = await startWithReport('codex', { FAKE_CODEX_ISOLATION: variant })
    try {
      await assert.rejects(run.started)
      assertIsolationRefusal(run.events)
      assert.equal(run.report().turnStartParams, null)
    } finally {
      await run.close()
    }
  })
}

for (const mode of ['failed_tool', 'tool_error']) {
  test(`codex: ferramenta que falha aparece como erro (${mode})`, async () => {
    const run = await startWithReport('codex', { FAKE_AGENT_MODE: mode })
    try {
      await (await run.started).sendPrompt('oi')
      const result = await run.waitFor(e => e.type === 'tool_result')
      assert.ok(result.type === 'tool_result')
      assert.equal(result.isError, true)
      assert.match(JSON.stringify(result.output), /faixa não encontrada/)
      const [call] = run.report().approvals
      assert.equal(call.decision?.success, false)
      assert.match(JSON.stringify(call.decision?.contentItems), /faixa não encontrada/)
    } finally {
      await run.close()
    }
  })
}

test('Codex antigo, que ignora o isolamento, pede para atualizar em vez de soar como perigo', async () => {
  const run = await startWithReport('codex', { FAKE_CODEX_ISOLATION: 'isolation_ignored' })
  try {
    await assert.rejects(run.started)
    const errors = run.events.flatMap(e => (e.type === 'error' ? [e.error] : []))
    assert.deepEqual(errors.map(e => e.code), ['agent_outdated'])
    assert.match(errors[0].hint, /Atualize o Codex para a versão 0\.180\.0/)
    assert.doesNotMatch(`${errors[0].message} ${errors[0].hint}`, /bloque|perig|segur|isolamento|RNF|MCP/i)
    assert.equal(run.report().turnStartParams, null)
  } finally {
    await run.close()
  }
})

test('codex: parar cancela a ferramenta em andamento e o resultado atrasado nao aparece depois', async () => {
  const run = await startWithReport('codex', {})
  const until = async (condition: () => boolean) => {
    for (let i = 0; i < 200 && !condition(); i += 1) await new Promise(done => setTimeout(done, 10))
    assert.ok(condition())
  }
  try {
    const session = await run.started
    await session.sendPrompt('[slow_tool] oi')
    await until(() => run.mcp.calls.length === 1)
    await session.interrupt()
    const stopped = await run.waitFor(e => e.type === 'turn_completed')
    assert.ok(stopped.type === 'turn_completed' && stopped.interrupted)
    await until(() => run.mcp.cancelledRequests.length === 1)

    // The cancelled tool answers late, and Codex reports it while the next turn runs.
    run.mcp.releaseSlowCalls()
    const before = run.events.length
    await session.sendPrompt('oi')
    await run.waitFor(e => run.events.indexOf(e) >= before && e.type === 'turn_completed')
    const results = run.events.filter(e => e.type === 'tool_result')
    assert.equal(results.length, 1, JSON.stringify(run.events))
    assert.match(JSON.stringify(results[0]), /from-codex/)
    assert.equal(run.events.some(e => e.type === 'error'), false)
  } finally {
    run.mcp.releaseSlowCalls()
    await run.close()
  }
})

test('codex: ferramenta pedida depois de parar e recusada sem chegar ao deejAi', async () => {
  const run = await startWithReport('codex', {})
  try {
    const session = await run.started
    await session.sendPrompt('[late_tool] oi')
    await run.waitFor(e => e.type === 'text_delta')
    await session.interrupt()
    await run.waitFor(e => e.type === 'turn_completed')
    const before = run.events.length
    await session.sendPrompt('oi')
    await run.waitFor(e => run.events.indexOf(e) >= before && e.type === 'turn_completed')

    assert.deepEqual(run.mcp.calls.map(call => call.arguments.label), ['from-codex'])
    const replies = run.report().approvals.map((a: { decision?: { success?: boolean } }) => a.decision?.success)
    assert.deepEqual(replies, [false, false, true])
    // The person stopped it; the agent did nothing wrong.
    assert.equal(run.events.some(e => e.type === 'isolation_blocked' || e.type === 'error'), false)
  } finally {
    await run.close()
  }
})

test('codex: ferramenta pedida depois de encerrar a sessao nao chega ao deejAi', async () => {
  const run = await startWithReport('codex', {})
  try {
    const session = await run.started
    await session.sendPrompt('[late_tool] oi')
    await run.waitFor(e => e.type === 'text_delta')
    await session.stop()
    assert.equal(run.mcp.calls.length, 0)
  } finally {
    await run.close()
  }
})

test('codex: fim de resposta sem id nao prende a conversa seguinte', async () => {
  const run = await startWithReport('codex', {})
  try {
    const session = await run.started
    for (const [index, prompt] of ['[no_turn_id] oi', 'oi'].entries()) {
      await session.sendPrompt(prompt)
      await run.waitFor(() => run.events.filter(e => e.type === 'turn_completed').length > index)
    }
  } finally {
    await run.close()
  }
})

test('Codex antigo e recusado pela versao, antes de abrir a conversa', async () => {
  // thread/start would already start the person's own MCP servers.
  const run = await startWithReport('codex', { FAKE_CODEX_ISOLATION: 'old_version' })
  try {
    await assert.rejects(run.started)
    assert.deepEqual(run.events.flatMap(e => (e.type === 'error' ? [e.error.code] : [])), ['agent_outdated'])
    assert.equal(run.report().threadStartParams, null)
  } finally {
    await run.close()
  }
})

test('buildChildEnv: nao apaga as variaveis que escolhem o login da pessoa por nuvem ou certificado', () => {
  // https://code.claude.com/docs/en/env-vars
  const login = {
    CLAUDE_CODE_OAUTH_TOKEN: 'fake',
    CLAUDE_CODE_OAUTH_REFRESH_TOKEN: 'fake',
    CLAUDE_CODE_OAUTH_SCOPES: 'user:inference',
    CLAUDE_CODE_SKIP_BEDROCK_AUTH: '1',
    CLAUDE_CODE_SKIP_VERTEX_AUTH: '1',
    CLAUDE_CODE_SKIP_FOUNDRY_AUTH: '1',
    CLAUDE_CODE_SKIP_MANTLE_AUTH: '1',
    CLAUDE_CODE_SKIP_ANTHROPIC_AWS_AUTH: '1',
    CLAUDE_CODE_SKIP_ANTHROPIC_GOOGLE_CLOUD_AUTH: '1',
    CLAUDE_CODE_DISABLE_AUTH_REFRESH_LOCK: '1',
    CLAUDE_CODE_USE_BEDROCK: '1',
    CLAUDE_CODE_USE_VERTEX: '1',
    CLAUDE_CODE_USE_FOUNDRY: '1',
    CLAUDE_CODE_USE_MANTLE: '1',
    CLAUDE_CODE_USE_ANTHROPIC_AWS: '1',
    CLAUDE_CODE_USE_ANTHROPIC_GOOGLE_CLOUD: '1',
    CLAUDE_CODE_CERT_STORE: 'system',
    CLAUDE_CODE_CLIENT_CERT: '/fake/cert.pem',
    CLAUDE_CODE_CLIENT_KEY: '/fake/key.pem',
    CLAUDE_CODE_CLIENT_KEY_PASSPHRASE: 'fake',
    CLAUDE_CODE_API_KEY_HELPER_TTL_MS: '1000',
    CLAUDE_CODE_GOOGLE_CREDENTIAL_HOSTS: 'example.com',
    CLAUDE_CODE_SKIP_AWS_CRED_CACHE: '1',
  }
  const cleaned = buildChildEnv(undefined, {
    ...login,
    CLAUDE_CODE_USE_POWERSHELL_TOOL: '1',
    // Belongs to the session that started the app, not to the person's login.
    CLAUDE_CODE_MESSAGING_TOKEN: 'fake',
  })
  assert.deepEqual(Object.fromEntries(Object.keys(login).map(key => [key, cleaned[key]])), login)
  assert.equal(cleaned.CLAUDE_CODE_USE_POWERSHELL_TOOL, undefined)
  assert.equal(cleaned.CLAUDE_CODE_MESSAGING_TOKEN, undefined)
})

function findProgram(agent: AgentKind, pathValue: string, profile?: string): { command?: string; error?: { code: string } } {
  return findAgentProgram(agent, { Path: pathValue, USERPROFILE: profile }, 'win32')
}

function writeFiles(root: string, files: Record<string, string>) {
  for (const [name, content] of Object.entries(files)) {
    mkdirSync(dirname(join(root, name)), { recursive: true })
    writeFileSync(join(root, name), content, 'utf8')
  }
}

const EXE = 'MZ fake executable'
// What npm leaves in bin/claude.exe when it skips the install script, the default since npm 12.
const PLACEHOLDER = 'echo "Error: claude native binary not installed." >&2\n'
const manifest = (name: string) => JSON.stringify({ name, version: '1.0.0' })
const CLAUDE = 'node_modules/@anthropic-ai/claude-code'
const CODEX = 'node_modules/@openai/codex'
const CODEX_EXE = 'vendor/x86_64-pc-windows-msvc/bin/codex.exe'
const claudePackage = (exe: string, root = '') => ({
  [`${root}${CLAUDE}/package.json`]: manifest('@anthropic-ai/claude-code'),
  [`${root}${CLAUDE}/bin/claude.exe`]: exe,
})

// The launchers written by https://github.com/npm/cmd-shim and https://github.com/pnpm/cmd-shim
const npmHead =
  '@ECHO off\r\nGOTO start\r\n:find_dp0\r\nSET dp0=%~dp0\r\nEXIT /b\r\n:start\r\nSETLOCAL\r\nCALL :find_dp0\r\n'
const npmExeShim = (target: string) => `${npmHead}"%dp0%\\${target}"   %*\r\n`
const npmNodeShim = (target: string) =>
  `${npmHead}\r\nIF EXIST "%dp0%\\node.exe" (\r\n  SET "_prog=%dp0%\\node.exe"\r\n) ELSE (\r\n  SET "_prog=node"\r\n  SET PATHEXT=%PATHEXT:;.JS;=;%\r\n)\r\n\r\n` +
  `endLocal & goto #_undefined_# 2>NUL || title %COMSPEC% & "%_prog%"  "%dp0%\\${target}" %*\r\n`
const pnpmExeShim = (target: string) => `@SETLOCAL\r\n@"%~dp0\\${target}"   %*\r\n`
const pnpmNodeShim = (target: string) =>
  `@SETLOCAL\r\n@IF EXIST "%~dp0\\node.exe" (\r\n  "%~dp0\\node.exe"  "%~dp0\\${target}" %*\r\n) ELSE (\r\n` +
  `  @SET PATHEXT=%PATHEXT:;.JS;=;%\r\n  node  "%~dp0\\${target}" %*\r\n)\r\n`
const CLAUDE_TARGET = 'node_modules\\@anthropic-ai\\claude-code\\bin\\claude.exe'
const CODEX_TARGET = 'node_modules\\@openai\\codex\\bin\\codex.js'

test('Windows: acha o programa de verdade por tras dos atalhos do npm e do pnpm, e o do WinGet no PATH', async () => {
  const store = 'global/v11/abc'
  const winStore = '..\\global\\v11\\abc'
  const layouts: Array<{ name: string; agent: AgentKind; dir: string; files: Record<string, string>; exe: string }> = [
    {
      name: 'npm, claude',
      agent: 'claude',
      dir: 'npm',
      files: { 'npm/claude.cmd': npmExeShim(CLAUDE_TARGET), ...claudePackage(EXE, 'npm/') },
      exe: `npm/${CLAUDE}/bin/claude.exe`,
    },
    {
      name: 'npm 12, claude sem o passo de instalacao',
      agent: 'claude',
      dir: 'npm',
      files: {
        'npm/claude.cmd': npmExeShim(CLAUDE_TARGET),
        ...claudePackage(PLACEHOLDER, 'npm/'),
        [`npm/${CLAUDE}/node_modules/@anthropic-ai/claude-code-win32-x64/package.json`]: manifest(
          '@anthropic-ai/claude-code-win32-x64',
        ),
        [`npm/${CLAUDE}/node_modules/@anthropic-ai/claude-code-win32-x64/claude.exe`]: EXE,
      },
      exe: `npm/${CLAUDE}/node_modules/@anthropic-ai/claude-code-win32-x64/claude.exe`,
    },
    {
      name: 'npm, codex',
      agent: 'codex',
      dir: 'npm',
      files: {
        'npm/codex.cmd': npmNodeShim(CODEX_TARGET),
        [`npm/${CODEX}/package.json`]: manifest('@openai/codex'),
        [`npm/${CODEX}/bin/codex.js`]: '',
        // The platform package is an npm alias, so its own name is still @openai/codex.
        [`npm/${CODEX}/node_modules/@openai/codex-win32-x64/package.json`]: manifest('@openai/codex'),
        [`npm/${CODEX}/node_modules/@openai/codex-win32-x64/${CODEX_EXE}`]: EXE,
      },
      exe: `npm/${CODEX}/node_modules/@openai/codex-win32-x64/${CODEX_EXE}`,
    },
    {
      name: 'pnpm, claude',
      agent: 'claude',
      dir: 'bin',
      files: { 'bin/claude.cmd': pnpmExeShim(`${winStore}\\${CLAUDE_TARGET}`), ...claudePackage(EXE, `${store}/`) },
      exe: `${store}/${CLAUDE}/bin/claude.exe`,
    },
    {
      name: 'pnpm, codex',
      agent: 'codex',
      dir: 'bin',
      files: {
        'bin/codex.cmd': pnpmNodeShim(`${winStore}\\${CODEX_TARGET}`),
        [`${store}/${CODEX}/package.json`]: manifest('@openai/codex'),
        [`${store}/${CODEX}/bin/codex.js`]: '',
        [`${store}/node_modules/@openai/codex-win32-x64/package.json`]: manifest('@openai/codex'),
        [`${store}/node_modules/@openai/codex-win32-x64/${CODEX_EXE}`]: EXE,
      },
      exe: `${store}/node_modules/@openai/codex-win32-x64/${CODEX_EXE}`,
    },
    // WinGet links an .exe in this folder: winget-cli, src/AppInstallerCLICore/PortableInstaller.cpp
    ...(['claude', 'codex'] as const).map(agent => ({
      name: `WinGet, ${agent}`,
      agent,
      dir: 'WinGet/Links',
      files: { [`WinGet/Links/${agent}.exe`]: EXE },
      exe: `WinGet/Links/${agent}.exe`,
    })),
  ]
  for (const { name, agent, dir, files, exe } of layouts) {
    const root = makeTempDir('programa')
    try {
      writeFiles(root, files)
      const found = findProgram(agent, `${join(root, 'vazia')};"${join(root, dir)}"`)
      assert.equal(found.error, undefined, name)
      assert.equal(realpathSync(found.command ?? ''), realpathSync(join(root, exe)), name)
    } finally {
      rmSync(root, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
    }
  }
})

test('Windows: procura o Claude Code na pasta padrão só depois do PATH', () => {
  const profile = makeTempDir('perfil com acento á')
  try {
    const bin = join(profile, 'bin')
    writeFiles(profile, { '.local/bin/claude.exe': EXE, '.local/bin/codex.exe': EXE, 'bin/claude.exe': EXE })
    assert.equal(findProgram('claude', bin, profile).command, join(bin, 'claude.exe'))
    assert.equal(findProgram('codex', '', profile).error?.code, 'agent_not_installed')
    assert.equal(findProgram('claude', '', profile).command, join(profile, '.local', 'bin', 'claude.exe'))
  } finally {
    rmSync(profile, { recursive: true, force: true })
  }
})

test('Windows: mantém o aviso do PATH até achar um Claude Code válido na pasta padrão', () => {
  const profile = makeTempDir('perfil com acento á')
  try {
    const bin = join(profile, 'bin')
    assert.equal(findProgram('claude', bin, profile).error?.code, 'agent_not_installed')
    writeFiles(profile, { 'bin/claude.cmd': '@echo oi', '.local/bin/claude.exe': PLACEHOLDER })
    assert.equal(findProgram('claude', bin, profile).error?.code, 'windows_cmd_unsupported')
    writeFiles(profile, { '.local/bin/claude.exe': EXE })
    assert.equal(findProgram('claude', bin, profile).command, join(profile, '.local', 'bin', 'claude.exe'))
  } finally {
    rmSync(profile, { recursive: true, force: true })
  }
})

test('Windows: ignora USERPROFILE relativo mesmo com um executável na pasta atual', () => {
  const profile = mkdtempSync('deejai-perfil-')
  try {
    writeFiles(profile, { '.local/bin/claude.exe': EXE })
    assert.equal(findProgram('claude', '', profile).error?.code, 'agent_not_installed')
  } finally {
    rmSync(profile, { recursive: true, force: true })
  }
})

test('Windows: atalho que aponta para algo inesperado e recusado', async () => {
  const other = { 'outro/claude.exe': EXE, 'outro/package.json': manifest('outro') }
  const refused: Record<string, Record<string, string>> = {
    'outro programa': { 'claude.cmd': npmExeShim('outro\\claude.exe'), ...other },
    'pacote com outro nome': {
      'claude.cmd': npmExeShim(CLAUDE_TARGET),
      ...claudePackage(EXE),
      [`${CLAUDE}/package.json`]: manifest('outro'),
    },
    'comando solto': { 'claude.cmd': '@powershell -Command "echo oi" & claude.exe %*\r\n', ...claudePackage(EXE) },
    'arquivo .bat': { 'claude.bat': '@echo oi\r\n', ...claudePackage(EXE) },
    'programa que nao e executavel': { 'claude.cmd': npmExeShim(CLAUDE_TARGET), ...claudePackage(PLACEHOLDER) },
  }
  for (const [name, files] of Object.entries(refused)) {
    const root = makeTempDir('atalho')
    try {
      writeFiles(root, files)
      const found = findProgram('claude', root)
      assert.equal(found.command, undefined, name)
      assert.equal(found.error?.code, 'windows_cmd_unsupported', name)
      // A good install later in the PATH still counts.
      writeFiles(root, { 'boa/claude.exe': EXE })
      const next = findProgram('claude', `${root};${join(root, 'boa')}`)
      assert.equal(next.command, join(root, 'boa', 'claude.exe'), name)
    } finally {
      rmSync(root, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
    }
  }
  // pnpm launchers do leave their folder, so what counts is the package name and a real program.
  const root = makeTempDir('fora')
  try {
    writeFiles(root, {
      'a/b/claude.cmd': pnpmExeShim(`..\\..\\longe\\${CLAUDE_TARGET}`),
      ...claudePackage(EXE, 'longe/'),
    })
    const search = () => findProgram('claude', join(root, 'a', 'b'))
    assert.equal(search().command, join(root, 'longe', CLAUDE, 'bin', 'claude.exe'))
    writeFiles(root, { [`longe/${CLAUDE}/package.json`]: manifest('outro') })
    assert.equal(search().error?.code, 'windows_cmd_unsupported')
  } finally {
    rmSync(root, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
  }
  // A relative entry would run whatever sits in the current folder.
  assert.equal(findProgram('claude', '.;bin;').error?.code, 'agent_not_installed')
})

test('claude: conversa usando o programa achado no PATH, sem rodar o atalho', async () => {
  const root = makeTempDir('path')
  const windows = process.platform === 'win32'
  const marker = join(root, 'atalho-rodou.txt')
  const exe = windows ? `${CLAUDE}/bin/claude.exe` : 'claude'
  writeFiles(root, windows ? claudePackage('') : {})
  if (windows) {
    writeFileSync(join(root, 'claude.cmd'), `${npmExeShim(CLAUDE_TARGET)}echo x>"${marker}"\r\n`, 'utf8')
  }
  copyFileSync(process.execPath, join(root, exe))
  const run = await startWithReport('claude', { PATH: root }, { command: undefined })
  try {
    await (await run.started).sendPrompt('oi')
    await run.waitFor(e => e.type === 'turn_completed')
    assert.equal(existsSync(marker), false)
  } finally {
    await run.close()
    rmSync(root, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
  }
})

test('Versao: programa antigo pede para atualizar, e isso e diferente de nao estar instalado', async () => {
  // --permission-prompts exists since 2.1.259: https://code.claude.com/docs/en/cli-reference
  const old = fakeAgentOptions('claude', { FAKE_AGENT_VERSION: '2.1.258 (Claude Code)' })
  const oldCodex = fakeAgentOptions('codex', { FAKE_CODEX_ISOLATION: 'old_version' })
  for (const [agent, options, minimum] of [
    ['claude', old, '2.1.259'],
    // Compared as numbers, not as text.
    ['claude', fakeAgentOptions('claude', { FAKE_AGENT_VERSION: '2.0.999 (Claude Code)' }), '2.1.259'],
    ['codex', oldCodex, '0.180.0'],
  ] as const) {
    const status = await checkAgentStatus(agent, options)
    assert.equal(status.available, false, agent)
    assert.equal(status.error?.code, 'agent_outdated', agent)
    assert.ok(status.error?.hint.includes(minimum), agent)
    assert.match(status.error?.hint ?? '', /Atualize/)
  }

  const run = await startWithReport('claude', { FAKE_AGENT_VERSION: '2.1.258 (Claude Code)' })
  try {
    await assert.rejects(run.started)
    assert.deepEqual(run.events.map(e => (e.type === 'error' ? e.error.code : e.type)), ['agent_outdated'])
    // Refused before the conversation starts, so the fake never wrote its report.
    assert.throws(() => run.report())
  } finally {
    await run.close()
  }

  // An unknown format passes, as in Codex: the isolation is still checked before the first answer.
  for (const version of ['2.1.259 (Claude Code)', '2.1.1000 (Claude Code)', '2.10.0', '3.0.0', 'versao nova']) {
    const status = await checkAgentStatus('claude', fakeAgentOptions('claude', { FAKE_AGENT_VERSION: version }))
    assert.equal(status.loggedIn, true, version)
  }
})

for (const agent of ['claude', 'codex'] as const) test(`Versao: ${agent} que nao responde nao trava a ponte`, async () => {
  const env: Record<string, string> =
    agent === 'claude' ? { FAKE_AGENT_VERSION: 'hang' } : { FAKE_CODEX_ISOLATION: 'hang' }
  const options = { ...fakeAgentOptions(agent, env), versionCheckTimeoutMs: 300 }
  const startedAt = Date.now()
  const status = await checkAgentStatus(agent, options)
  assert.equal(status.available, false)
  assert.equal(status.error?.code, 'agent_not_responding')

  const run = await startWithReport(agent, env, { versionCheckTimeoutMs: 300 })
  try {
    await assert.rejects(run.started)
    const errors = run.events.flatMap(e => (e.type === 'error' ? [e.error] : []))
    assert.deepEqual(errors.map(e => e.code), ['agent_not_responding'])
    assert.match(errors[0].hint, /Tente de novo/)
    assert.ok(Date.now() - startedAt < 5000)
  } finally {
    await run.close()
  }
})

test('Windows: sem Git Bash nem PowerShell, a pessoa sabe o que instalar', async () => {
  const run = await startWithReport('claude', { FAKE_AGENT_MODE: 'no_shell' })
  try {
    await run.started
    await run.waitFor(e => e.type === 'stopped')
    const errors = run.events.flatMap(e => (e.type === 'error' ? [e.error] : []))
    assert.deepEqual(errors.map(e => e.code), ['windows_shell_missing'])
    assert.match(errors[0].hint, /Git/)
  } finally {
    await run.close()
  }
  const git = { CLAUDE_CODE_GIT_BASH_PATH: 'D:\\Git\\bin\\bash.exe' }
  assert.equal(buildChildEnv(undefined, git).CLAUDE_CODE_GIT_BASH_PATH, git.CLAUDE_CODE_GIT_BASH_PATH)
})

// Passes as soon as the condition holds; the limit only ends a test that already failed.
async function waitUntil(condition: () => boolean, what: string, limitMs = 5000) {
  const deadline = Date.now() + limitMs
  for (;;) {
    try {
      if (condition()) return
    } catch {
      // For example, a report that is still being written.
    }
    if (Date.now() > deadline) throw new Error(`Timed out waiting until ${what}`)
    await new Promise(done => setTimeout(done, 10))
  }
}

// Windows can keep a folder busy for a moment after the last process inside it ends.
// Try again from the event loop, which also works where rmSync's own retries do not.
async function removeFolder(path: string) {
  const deadline = Date.now() + 5000
  for (;;) {
    try {
      rmSync(path, { recursive: true, force: true })
      return
    } catch (error) {
      if (Date.now() > deadline) throw error
      await new Promise(done => setTimeout(done, 10))
    }
  }
}

for (const gate of ['[gate_reply]', '[gate_started]']) {
  // The app-server refuses turn/interrupt until it announces the turn, even after replying to turn/start:
  // https://github.com/openai/codex/blob/rust-v0.180.0/codex-rs/app-server/src/request_processors/turn_processor.rs
  const when = gate === '[gate_reply]' ? 'antes de o Codex responder' : 'entre a resposta e o aviso de inicio'
  test(`codex: parar ${when} vale assim que a resposta comeca`, async () => {
    const gateDir = makeTempDir('codex-gate')
    const gateFile = join(gateDir, 'open')
    const run = await startWithReport('codex', { FAKE_AGENT_GATE: gateFile })
    try {
      const session = await run.started
      const sent = session.sendPrompt(`${gate} oi`)
      await waitUntil(() => run.report().turnStartParams !== null, 'Codex received the prompt')
      if (gate === '[gate_started]') await sent
      const stopping = session.interrupt()
      writeFileSync(gateFile, '')
      await Promise.all([sent, stopping])
      const stopped = await run.waitFor(isTurnEnd)
      assert.ok(stopped.type === 'turn_completed' && stopped.interrupted, JSON.stringify(run.events))

      // The stop belongs to that turn only.
      const before = run.events.length
      await session.sendPrompt('oi')
      const next = await run.waitFor(e => run.events.indexOf(e) >= before && isTurnEnd(e))
      assert.ok(next.type === 'turn_completed' && !next.interrupted, JSON.stringify(run.events))
    } finally {
      await run.close()
      rmSync(gateDir, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
    }
  })
}

test('codex: parar responde mesmo se a resposta falhar sem ter comecado', async () => {
  const gateDir = makeTempDir('codex-gate')
  const gateFile = join(gateDir, 'open')
  const run = await startWithReport('codex', { FAKE_AGENT_GATE: gateFile })
  try {
    const session = await run.started
    await session.sendPrompt('[fails_unannounced] oi')
    let answered = 0
    const stop = () => void session.interrupt().then(() => (answered += 1))
    stop()
    writeFileSync(gateFile, '')
    await run.waitFor(e => e.type === 'error')
    await waitUntil(() => answered === 1, 'the pending stop is answered')
    stop()
    await waitUntil(() => answered === 2, 'a stop with nothing running is answered')

    const before = run.events.length
    await session.sendPrompt('oi')
    const next = await run.waitFor(e => run.events.indexOf(e) >= before && isTurnEnd(e))
    assert.ok(next.type === 'turn_completed' && !next.interrupted, JSON.stringify(run.events))
  } finally {
    await run.close()
    rmSync(gateDir, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
  }
})

test('codex: o fim atrasado da resposta anterior nao desfaz a parada da nova', async () => {
  const gateDir = makeTempDir('codex-gate')
  const gateFile = join(gateDir, 'open')
  const run = await startWithReport('codex', { FAKE_AGENT_GATE: gateFile })
  try {
    const session = await run.started
    await session.sendPrompt('[late_end] oi')
    await run.waitFor(e => e.type === 'text_delta')
    await session.interrupt()
    await session.sendPrompt('[gate_started] oi')
    await run.waitFor(isTurnEnd)

    // Only the first turn has ended; Codex has not announced the second one yet.
    const stopping = session.interrupt()
    writeFileSync(gateFile, '')
    await stopping
    await run.waitFor(() => run.events.filter(isTurnEnd).length === 2)
    assert.ok(
      run.events.filter(isTurnEnd).every(e => e.type === 'turn_completed' && e.interrupted),
      JSON.stringify(run.events),
    )
  } finally {
    await run.close()
    rmSync(gateDir, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
  }
})

test('claude: o token da sessao nao vai para arquivo nem para a linha de comando (RNF-09)', async () => {
  const run = await startWithReport('claude', {})
  try {
    const session = await run.started
    await session.sendPrompt('oi')
    await run.waitFor(isTurnEnd)
    // The agent still gets in with it.
    assert.equal(run.mcp.calls.length, 1)
    assert.equal(run.mcp.unauthorizedAttempts, 0)

    const config = readFileSync(session.launchSpec.mcpConfigPath ?? '', 'utf8')
    assert.equal(config.includes(run.mcp.token), false, 'o token esta no arquivo de configuracao')
    assert.equal(JSON.stringify(run.report().argv).includes(run.mcp.token), false)

    // Only the agent of this session has it: not the version check, nor the bridge, nor a later agent
    // when the app itself was opened by one.
    assert.equal(run.report().versionCheckSawSession, false)
    assert.equal(Object.values(process.env).includes(run.mcp.token), false)
    assert.deepEqual(buildChildEnv(undefined, { DEEJAI_SESSION: 'fake', Deejai_Session: 'fake' }), {})
  } finally {
    await run.close()
  }
})

// A copy of the bridge in its own process, with a session open, sharing the temporary folder `root`.
async function openBridgeCopy(root: string, treeFile: string) {
  const child = spawn(process.execPath, [bridgeProcessScript], {
    stdio: ['pipe', 'pipe', 'ignore'],
    windowsHide: true,
    env: { ...process.env, TEMP: root, TMP: root, TMPDIR: root, FAKE_AGENT_TREE: treeFile },
  })
  const exited = new Promise<void>(done => child.once('exit', () => done()))
  const replies: Array<{ id?: string; ok?: boolean }> = []
  createInterface({ input: child.stdout!, crlfDelay: Infinity }).on('line', line => replies.push(JSON.parse(line)))
  const request = async (id: string, payload: object) => {
    child.stdin!.write(`${JSON.stringify({ id, ...payload })}\n`)
    await waitUntil(() => replies.some(reply => reply.id === id && reply.ok === true), `the bridge answers ${id}`)
  }
  const openSession = () =>
    request('start', {
      op: 'start',
      agent: 'claude',
      mcp: { url: 'http://127.0.0.1:9/mcp', token: 'fake' },
      options: { command: process.execPath, commandArgsPrefix: [fakeClaudeScript] },
    })
  return { child, exited, request, openSession }
}

function isProcessAlive(pid: number) {
  try {
    process.kill(pid, 0)
    return true
  } catch {
    return false
  }
}

test('Sobras de uma queda somem na abertura seguinte, sem tocar no que esta em uso ou nao e nosso', async () => {
  const outside = makeTempDir('sobras')
  const root = join(outside, 'temp')
  mkdirSync(root)
  const tree = (name: string) => join(outside, `${name}.json`)
  const copies: Array<Awaited<ReturnType<typeof openBridgeCopy>>> = []
  const open = async (name: string) => {
    const copy = await openBridgeCopy(root, tree(name))
    copies.push(copy)
    return copy
  }
  try {
    const other = await open('other')
    await other.openSession()
    const inUse = readdirSync(root)
    assert.ok(inUse.length > 0)

    const crashed = await open('crashed')
    await crashed.openSession()
    await waitUntil(() => existsSync(tree('crashed')) && readFileSync(tree('crashed'), 'utf8').endsWith('}'), 'the agent runs')
    crashed.child.kill('SIGKILL')
    await crashed.exited
    // In the app, the group of processes ends both of them together with the bridge.
    const { agent, child } = JSON.parse(readFileSync(tree('crashed'), 'utf8')) as { agent: number; child: number }
    process.kill(child, 'SIGKILL')
    await waitUntil(() => !isProcessAlive(agent) && !isProcessAlive(child), 'the agent and its child are gone')
    const leftovers = readdirSync(root).filter(name => !inUse.includes(name))
    assert.ok(leftovers.length > 0, 'a queda precisa deixar uma sobra para o teste valer')

    // Folders of the person: one with a similar name and one with the very shape of ours. The new names
    // differ by a digit, because on Windows a name that differs only in letter case is the same name.
    const [sample] = leftovers
    const lookalike = sample.slice(0, -1) + (sample.endsWith('0') ? '1' : '0')
    const personal = ['deejai-bridge-notas', lookalike]
    for (const name of personal) {
      mkdirSync(join(root, name))
      writeFileSync(join(root, name, 'leia.txt'), 'meu')
    }

    // What the other copy has just before it starts an agent: no process inside holds the folder yet.
    const justCreated = sample.replace(`${crashed.child.pid}`, `${other.child.pid}`)
    assert.notEqual(justCreated, sample)
    cpSync(join(root, sample), join(root, justCreated), { recursive: true })
    const marker = join(root, justCreated, 'deejai-bridge.json')
    writeFileSync(marker, readFileSync(marker, 'utf8').replace(`${crashed.child.pid}`, `${other.child.pid}`))
    inUse.push(justCreated)

    // Links are never followed: one inside a leftover, and one that passes for a leftover.
    const linked = join(outside, 'musicas')
    cpSync(join(root, sample), linked, { recursive: true })
    writeFileSync(join(linked, 'leia.txt'), 'meu')
    symlinkSync(linked, join(root, sample, 'atalho'), 'junction')
    const linkName = sample.slice(0, -1) + (sample.endsWith('2') ? '3' : '2')
    symlinkSync(linked, join(root, linkName), 'junction')
    const linkedFiles = readdirSync(linked)

    const next = await open('next')
    await waitUntil(() => leftovers.every(name => !existsSync(join(root, name))), 'the leftovers are gone')
    // Once it has left, nothing else can be removed.
    next.child.stdin!.end()
    await next.exited
    for (const name of personal) assert.equal(readFileSync(join(root, name, 'leia.txt'), 'utf8'), 'meu')
    for (const name of inUse) assert.ok(existsSync(join(root, name)), `${name} esta em uso`)
    assert.ok(existsSync(marker))
    assert.deepEqual(readdirSync(linked), linkedFiles)
    assert.ok(existsSync(join(root, linkName, 'leia.txt')))
    await other.request('ping', { op: 'ping' })
  } finally {
    for (const { child, exited } of copies) {
      if (child.exitCode === null && child.signalCode === null) child.kill('SIGKILL')
      await exited
    }
    // The helpers the fake agents left behind, each started by this test.
    for (const name of ['other', 'crashed']) {
      if (!existsSync(tree(name))) continue
      const { agent, child } = JSON.parse(readFileSync(tree(name), 'utf8')) as { agent: number; child: number }
      if (isProcessAlive(child)) process.kill(child, 'SIGKILL')
      // Windows does not remove a folder while a process is still inside it.
      await waitUntil(() => !isProcessAlive(agent) && !isProcessAlive(child), `the processes of ${name} are gone`)
    }
    await removeFolder(outside)
  }
})

test('Ponte TCP: sai sozinha se o app cair antes de se conectar', async () => {
  const child = spawn(process.execPath, [bridgeProcessScript, '--tcp', '--host-timeout-ms', '200'], {
    stdio: ['ignore', 'pipe', 'ignore'],
    windowsHide: true,
  })
  try {
    await waitUntil(() => child.exitCode !== null, 'the bridge leaves')
  } finally {
    if (child.exitCode === null) child.kill('SIGKILL')
  }
})

test('Instruções (RF-10, RF-31, RF-40): distribuir mashups pelo set salvo pedido explícito de agrupamento', () => {
  // In a 52-song queue, a general mixing request should not move three pairs into slots 1–6.
  const guidance = AGENT_INSTRUCTIONS.split('\n').filter(line => /mashup/i.test(line)).join(' ')
  assert.match(guidance, /(?:spread|distribute|space)\b[^.]*mashups?[^.]*\b(?:queue|set)\b/i,
    'Orientar a distribuição dos mashups ao longo da fila')
  assert.match(guidance, /(?:do not|don’t|don't|avoid|never)\b[^.]*\b(?:pairs|mashups)\b[^.]*\b(?:front|start|beginning)\b/i,
    'Evitar concentrar as duplas no começo da fila')
  assert.match(guidance, /unless\b[^.]*\bexplicitly\b[^.]*\b(?:asks?|requests?|requested|asked)\b/i,
    'Permitir o agrupamento quando a pessoa pedir explicitamente')
})

test('Instrucoes (RF-10): Claude Code e Codex recebem o mesmo texto, e o arquivo do Claude some no fim', async () => {
  const claudeRun = await startWithReport('claude', {})
  const codexRun = await startWithReport('codex', {})
  let promptPath: string | undefined
  try {
    const claudeSession = await claudeRun.started
    const codexSession = await codexRun.started

    promptPath = claudeSession.launchSpec.systemPromptPath
    assert.ok(promptPath && existsSync(promptPath), 'Claude precisa receber um arquivo de instrucoes da sessao')
    assert.equal(existsSync(join(claudeSession.launchSpec.cwd, 'instructions.txt')), false)

    await claudeSession.sendPrompt('oi')
    await claudeRun.waitFor(e => e.type === 'turn_completed')
    await codexSession.sendPrompt('oi')
    await codexRun.waitFor(e => e.type === 'turn_completed')

    const claudeReport = claudeRun.report() as { argv: string[]; systemPrompt: string | null }
    const codexReport = codexRun.report() as {
      threadStartParams: { baseInstructions: string; developerInstructions: string }
    }

    const flagIdx = claudeReport.argv.indexOf('--system-prompt-file')
    assert.ok(flagIdx >= 0, 'Claude precisa receber --system-prompt-file')
    assert.equal(claudeReport.argv[flagIdx + 1], promptPath)

    const claudeText = claudeReport.systemPrompt ?? ''
    const { baseInstructions, developerInstructions } = codexReport.threadStartParams
    const codexText = `${baseInstructions}\n\n${developerInstructions}`

    assert.ok(claudeText.length > 0)
    assert.equal(claudeText, codexText, 'Claude Code e Codex precisam receber exatamente o mesmo texto de instrucoes')
    for (const label of ['Troca suave', 'Troca de graves', 'Subida', 'Corte seco']) {
      assert.ok(claudeText.includes(label), `Instrucoes precisam trazer o nome da tela: ${label}`)
    }
  } finally {
    await claudeRun.close()
    await codexRun.close()
  }
  assert.ok(promptPath)
  assert.equal(existsSync(promptPath), false, 'Arquivo de instrucoes precisa ser apagado ao encerrar')
})
