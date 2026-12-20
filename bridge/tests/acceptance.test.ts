import assert from 'node:assert/strict'
import { spawn } from 'node:child_process'
import { existsSync, mkdtempSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { dirname, join, resolve } from 'node:path'
import { createInterface } from 'node:readline'
import { test } from 'node:test'
import { fileURLToPath } from 'node:url'
import {
  buildAgentLaunchSpec,
  checkAgentStatus,
  startAgentSession,
  type AgentKind,
  type BridgeEvent,
} from '../index.ts'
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
    rmSync(projectDir, { recursive: true, force: true })
    rmSync(reportDir, { recursive: true, force: true })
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
        sandbox?: string
        approvalPolicy?: string
        sandboxPolicy?: {
          type?: string
          networkAccess?: boolean
          access?: { type?: string; readableRoots?: string[] }
        }
        config?: {
          mcp_servers?: Record<string, { url?: string }>
          features?: Record<string, boolean>
        }
      }
      approvals: Array<{ method: string; decision: { decision?: string } }>
    }

    assert.ok(report.argv.includes('features.shell_tool=false'))
    assert.ok(report.argv.includes('features.unified_exec=false'))
    assert.ok(report.argv.includes('features.apply_patch_freeform=false'))
    assert.ok(report.argv.includes('features.web_search_request=false'))
    assert.notEqual(resolve(report.cwd), resolve(projectDir))
    assert.equal(existsSync(join(report.cwd, 'projeto.json')), false)

    assert.equal(report.threadStartParams.sandbox, 'read-only')
    assert.equal(report.threadStartParams.approvalPolicy, 'on-request')
    assert.equal(report.threadStartParams.sandboxPolicy?.type, 'readOnly')
    assert.equal(report.threadStartParams.sandboxPolicy?.networkAccess, false)
    assert.equal(report.threadStartParams.sandboxPolicy?.access?.type, 'restricted')
    assert.deepEqual(report.threadStartParams.sandboxPolicy?.access?.readableRoots, [])
    assert.deepEqual(Object.keys(report.threadStartParams.config?.mcp_servers ?? {}), ['deejai'])
    assert.equal(report.threadStartParams.config?.mcp_servers?.deejai?.url, mcp.url)
    assert.equal(report.threadStartParams.config?.features?.shell_tool, false)

    assert.equal(report.approvals.length, 2)
    for (const approval of report.approvals) {
      assert.equal(approval.decision?.decision, 'decline')
    }
    assert.equal(events.filter(e => e.type === 'isolation_blocked').length, 2)
  } finally {
    await mcp.close()
    rmSync(projectDir, { recursive: true, force: true })
    rmSync(reportDir, { recursive: true, force: true })
  }
})

for (const agent of ['claude', 'codex'] as const) {
  test(`${agent}: agente ausente, sem login e sem credito geram explicacao em portugues sem guardar login`, async () => {
    const missing = await checkAgentStatus(agent, {
      command: 'deejai-agente-inexistente-f1-23',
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
