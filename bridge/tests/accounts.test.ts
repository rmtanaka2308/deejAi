// Acceptance tests for configurable AI accounts (#574, RF-11, RNF-09).
// Uses only temporary folders and the existing fakeClaude.mjs / fakeCodex.mjs programs;
// never reads or modifies real ~/.claude* or ~/.codex* folders.
import assert from 'node:assert/strict'
import { spawn } from 'node:child_process'
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { dirname, join, resolve } from 'node:path'
import { createInterface } from 'node:readline'
import { test } from 'node:test'
import { fileURLToPath } from 'node:url'
import {
  checkAgentStatus,
  startAgentSession,
  type AgentCommandOptions,
  type AgentKind,
} from '../index.ts'
import { startFakeMcpServer } from './fakeMcpServer.ts'

const here = dirname(fileURLToPath(import.meta.url))
const fakeClaudeScript = resolve(here, 'fakeClaude.mjs')
const fakeCodexScript = resolve(here, 'fakeCodex.mjs')
const bridgeProcessScript = resolve(here, '../process.ts')

// Extended options expected by part 1 of #574 (not yet present in AgentCommandOptions).
type AccountOptions = AgentCommandOptions & { configDir?: string }

function fakeOptions(agent: AgentKind, extra: AccountOptions = {}): AccountOptions {
  return {
    command: process.execPath,
    commandArgsPrefix: [agent === 'claude' ? fakeClaudeScript : fakeCodexScript],
    allowUnverifiedCodex: agent === 'codex',
    ...extra,
  }
}

function withTempRoot(fn: (root: string) => Promise<void>) {
  const root = mkdtempSync(join(tmpdir(), 'deejai-accounts-'))
  return fn(root).finally(() => {
    rmSync(root, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
  })
}

function makeAccountFolder(root: string, name: string, loggedIn: boolean): string {
  const dir = join(root, name)
  mkdirSync(dir, { recursive: true })
  if (loggedIn) writeFileSync(join(dir, 'fake-login'), '')
  return dir
}

function withEnv<T>(vars: Record<string, string | undefined>, fn: () => Promise<T>): Promise<T> {
  const previous = new Map<string, string | undefined>()
  for (const [key, value] of Object.entries(vars)) {
    previous.set(key, process.env[key])
    if (value === undefined) delete process.env[key]
    else process.env[key] = value
  }
  return fn().finally(() => {
    for (const [key, value] of previous) {
      if (value === undefined) delete process.env[key]
      else process.env[key] = value
    }
  })
}

function envVarFor(agent: AgentKind): 'CLAUDE_CONFIG_DIR' | 'CODEX_HOME' {
  return agent === 'claude' ? 'CLAUDE_CONFIG_DIR' : 'CODEX_HOME'
}

for (const agent of ['claude', 'codex'] as const) {
  test(`contas (${agent}): pasta padrao herda variavel de ambiente de abertura`, async () => {
    await withTempRoot(async root => {
      const loggedInDir = makeAccountFolder(root, 'logged-in', true)
      const loggedOutDir = makeAccountFolder(root, 'logged-out', false)
      const envVar = envVarFor(agent)

      const ok = await checkAgentStatus(agent, fakeOptions(agent, {
        env: { FAKE_AGENT_AUTH: 'by_folder', [envVar]: loggedInDir },
      }))
      assert.equal(ok.available, true)
      assert.equal(ok.loggedIn, true)

      const out = await checkAgentStatus(agent, fakeOptions(agent, {
        env: { FAKE_AGENT_AUTH: 'by_folder', [envVar]: loggedOutDir },
      }))
      assert.equal(out.available, true)
      assert.equal(out.loggedIn, false)
      assert.equal(out.error?.code, 'not_logged_in')
    })
  })

  test(`contas (${agent}): configDir sobrescreve a variavel herdada ao verificar estado`, async () => {
    await withTempRoot(async root => {
      const loggedInDir = makeAccountFolder(root, 'logged-in', true)
      const loggedOutDir = makeAccountFolder(root, 'logged-out', false)
      const envVar = envVarFor(agent)

      // Startup env points to a logged-out account; selected account is logged in.
      const connected = await checkAgentStatus(agent, fakeOptions(agent, {
        env: { FAKE_AGENT_AUTH: 'by_folder', [envVar]: loggedOutDir },
        configDir: loggedInDir,
      }))
      assert.equal(connected.available, true)
      assert.equal(connected.loggedIn, true)
      assert.equal(connected.error, undefined)

      // Startup env points to a logged-in account; selected account is logged out.
      const disconnected = await checkAgentStatus(agent, fakeOptions(agent, {
        env: { FAKE_AGENT_AUTH: 'by_folder', [envVar]: loggedInDir },
        configDir: loggedOutDir,
      }))
      assert.equal(disconnected.available, true)
      assert.equal(disconnected.loggedIn, false)
      assert.equal(disconnected.error?.code, 'not_logged_in')
    })
  })

  test(`contas (${agent}): pasta inexistente ou arquivo retorna account_folder_missing sem vazar o caminho`, async () => {
    await withTempRoot(async root => {
      const missingDir = join(root, 'pasta-que-nao-existe')
      const regularFile = join(root, 'nao-e-pasta.txt')
      writeFileSync(regularFile, 'secret-content-must-not-be-read')

      const missing = await checkAgentStatus(agent, fakeOptions(agent, {
        env: { FAKE_AGENT_AUTH: 'by_folder' },
        configDir: missingDir,
      }))
      assert.equal(missing.available, false)
      assert.equal(missing.loggedIn, false)
      assert.equal(missing.error?.code, 'account_folder_missing')
      assert.equal(existsSync(missingDir), false, 'nao deve criar a pasta ausente')
      assert.ok(!missing.error?.message.includes(missingDir), 'mensagem nao deve vazar o caminho')
      assert.ok(!missing.error?.hint.includes(missingDir), 'dica nao deve vazar o caminho')

      const notADir = await checkAgentStatus(agent, fakeOptions(agent, {
        env: { FAKE_AGENT_AUTH: 'by_folder' },
        configDir: regularFile,
      }))
      assert.equal(notADir.available, false)
      assert.equal(notADir.loggedIn, false)
      assert.equal(notADir.error?.code, 'account_folder_missing')
      assert.ok(!notADir.error?.message.includes('secret-content-must-not-be-read'))
      assert.ok(!notADir.error?.message.includes(regularFile))
    })
  })
}

for (const agent of ['claude', 'codex'] as const) {
  test(`contas (${agent}): iniciar sessao com pasta inexistente recusa com account_folder_missing sem vazar o caminho`, async () => {
    await withTempRoot(async root => {
      const missingDir = join(root, 'sessao-pasta-inexistente')
      const mcp = await startFakeMcpServer()
      const events: Array<{ type: string; error?: { code?: string; message?: string; hint?: string } }> = []
      try {
        await assert.rejects(
          () =>
            startAgentSession({
              agent,
              mcp: { url: mcp.url, token: mcp.token },
              onEvent: event => events.push(event as typeof events[number]),
              ...fakeOptions(agent, { configDir: missingDir }),
            }),
          (err: unknown) => {
            const agentError = (err as { agentError?: { code?: string; message?: string; hint?: string } }).agentError
            assert.equal(agentError?.code, 'account_folder_missing')
            assert.ok(!agentError?.message?.includes(missingDir))
            assert.ok(!agentError?.hint?.includes(missingDir))
            return true
          },
        )
        assert.equal(existsSync(missingDir), false, 'nao deve criar a pasta ausente')
        assert.equal(events.at(-1)?.type, 'error')
        assert.equal(events.at(-1)?.error?.code, 'account_folder_missing')
      } finally {
        await mcp.close()
      }
    })
  })
}

for (const agent of ['claude', 'codex'] as const) {
  test(`contas (${agent}): troca entre contas e volta ao padrao sem vazar variavel entre sessoes`, async () => {
    await withTempRoot(async root => {
      const envVar = envVarFor(agent)
      const startupDir = makeAccountFolder(root, 'startup', true)
      const accountA = makeAccountFolder(root, 'account-a', true)
      const accountB = makeAccountFolder(root, 'account-b', true)
      const reportPath = join(root, 'report.json')
      const mcp = await startFakeMcpServer()

      try {
        await withEnv({ [envVar]: startupDir, FAKE_AGENT_REPORT: reportPath }, async () => {
          for (const [configDir, expected] of [
            [accountA, accountA],
            [accountB, accountB],
            [undefined, startupDir],
          ] as const) {
            const session = await startAgentSession({
              agent,
              mcp: { url: mcp.url, token: mcp.token },
              onEvent: () => {},
              ...fakeOptions(agent, configDir ? { configDir } : {}),
            })
            await session.stop()
            const report = JSON.parse(readFileSync(reportPath, 'utf8')) as {
              envSnapshot: Record<string, string | null>
            }
            assert.equal(report.envSnapshot[envVar], expected)
            assert.equal(process.env[envVar], startupDir, 'nao deve alterar process.env')
          }
        })
      } finally {
        await mcp.close()
      }
    })
  })
}

test('contas: processo da ponte aceita configDir em op status e nao altera pasta de login', async () => {
  await withTempRoot(async root => {
    const startupOut = makeAccountFolder(root, 'startup-out', false)
    const accountIn = makeAccountFolder(root, 'account-in', true)
    const missingDir = join(root, 'nao-existe')
    // Sentinel file mimicking a credential file; bridge must never read or return its contents.
    const sentinel = 'token-falso-nao-pode-vazar'
    writeFileSync(join(accountIn, '.credentials.json'), `{invalid json ${sentinel}`)

    const child = spawn(process.execPath, [bridgeProcessScript], {
      env: {
        ...process.env,
        FAKE_AGENT_AUTH: 'by_folder',
        CLAUDE_CONFIG_DIR: startupOut,
      },
      stdio: ['pipe', 'pipe', 'pipe'],
      windowsHide: true,
    })

    assert.ok(child.stdout && child.stdin)
    const stdout = child.stdout
    const stdin = child.stdin
    const rl = createInterface({ input: stdout })
    const lines: Array<Record<string, unknown>> = []
    let notify: (() => void) | null = null
    rl.on('line', line => {
      lines.push(JSON.parse(line) as Record<string, unknown>)
      notify?.()
    })

    const waitFor = (pred: (msg: Record<string, unknown>) => boolean, timeoutMs = 5000) =>
      new Promise<Record<string, unknown>>((resolvePromise, reject) => {
        const check = () => {
          const hit = lines.find(pred)
          if (hit) {
            clearTimeout(timer)
            notify = null
            resolvePromise(hit)
          }
        }
        const timer = setTimeout(() => {
          notify = null
          reject(new Error(`Timeout waiting for bridge message. Got: ${JSON.stringify(lines)}`))
        }, timeoutMs)
        notify = check
        check()
      })

    try {
      await waitFor(msg => msg.ready === true)

      const baseOptions = {
        command: process.execPath,
        commandArgsPrefix: [fakeClaudeScript],
      }

      stdin.write(`${JSON.stringify({
        id: '1',
        op: 'status',
        agent: 'claude',
        options: { ...baseOptions, configDir: accountIn },
      })}\n`)
      const connectedReply = await waitFor(msg => msg.id === '1')
      const connectedStatus = connectedReply.status as { available: boolean; loggedIn: boolean }
      assert.equal(connectedStatus.available, true)
      assert.equal(connectedStatus.loggedIn, true)

      stdin.write(`${JSON.stringify({
        id: '2',
        op: 'status',
        agent: 'claude',
        options: { ...baseOptions, configDir: missingDir },
      })}\n`)
      const missingReply = await waitFor(msg => msg.id === '2')
      const missingStatus = missingReply.status as {
        available: boolean
        loggedIn: boolean
        error?: { code: string; message: string; hint: string }
      }
      assert.equal(missingStatus.available, false)
      assert.equal(missingStatus.loggedIn, false)
      assert.equal(missingStatus.error?.code, 'account_folder_missing')
      assert.ok(!JSON.stringify(missingReply).includes(missingDir))
      assert.ok(!JSON.stringify(connectedReply).includes(sentinel))

      stdin.write(`${JSON.stringify({ id: '3', op: 'shutdown' })}\n`)
      await waitFor(msg => msg.id === '3')
    } finally {
      rl.close()
      if (child.exitCode === null) child.kill('SIGKILL')
    }
  })
})
