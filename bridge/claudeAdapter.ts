import { spawn, type ChildProcess } from 'node:child_process'
import { randomUUID } from 'node:crypto'
import { createInterface } from 'node:readline'
import { endAgent } from './agentProcess.ts'
import { createClaudeControl, createModelSwitch } from './claudeControl.ts'
import { createClaudeFailures } from './claudeFailures.ts'
import {
  AgentFailure,
  agentNotInstalledError,
  agentNotRespondingError,
  agentOutdatedError,
  classifyAgentErrorText,
  failureError,
  isolationFailedError,
  retryingEvent,
  usageWarningEvent,
  windowsCmdShimError,
} from './errors.ts'
import { AGENT_INSTRUCTIONS } from './instructions.ts'
import {
  assertLoopbackMcpTarget,
  buildChildEnv,
  isSpawnEinval,
  resolveAccountEnv,
  SESSION_TOKEN_VAR,
} from './isolation.ts'
import { isOutdated, MIN_VERSIONS, resolveAgentCommand, VERSION_CHECK_TIMEOUT_MS } from './program.ts'
import { createSessionFolder } from './sessionFolder.ts'
import type {
  AgentCommandOptions,
  AgentError,
  AgentSession,
  AgentStatus,
  BridgeSessionOptions,
  LaunchSpec,
  McpServerTarget,
  ModelChoice,
} from './types.ts'

// What still gets in with --restricted and --strict-mcp-config: https://code.claude.com/docs/en/env-vars
const ISOLATION_ENV: Record<string, string> = {
  CLAUDE_CODE_DISABLE_ARTIFACT: '1',
  // Otherwise an @file mention in the prompt is replaced by the contents of that file.
  CLAUDE_CODE_DISABLE_ATTACHMENTS: '1',
  CLAUDE_CODE_DISABLE_AUTO_MEMORY: '1',
  CLAUDE_CODE_DISABLE_CLAUDE_MDS: '1',
  ENABLE_CLAUDEAI_MCP_SERVERS: 'false',
}

const ISOLATION_CHECK_TIMEOUT_MS = 60_000

// Claude Code keeps this tool while any other one is available. It only ends the conversation:
// https://code.claude.com/docs/en/tools-reference
const UNREMOVABLE_TOOLS = ['EndConversation']

// The isolation values win over the person's environment, whatever the letter case on Windows.
export function applyClaudeIsolationEnv(base: Record<string, string | undefined>) {
  const env = { ...base }
  for (const key of Object.keys(env)) {
    if (key.toUpperCase() in ISOLATION_ENV) delete env[key]
  }
  return { ...env, ...ISOLATION_ENV }
}

export function buildClaudeSessionEnv(overrides?: Record<string, string | undefined>) {
  return applyClaudeIsolationEnv(buildChildEnv(overrides))
}

// An unknown format is refused, because it says nothing about what the agent can reach.
function isIsolatedInit(msg: Record<string, unknown>, serverName: string): boolean {
  const { tools, mcp_servers: servers } = msg
  return (
    Array.isArray(tools) &&
    tools.every(
      tool =>
        typeof tool === 'string' &&
        (tool.startsWith(`mcp__${serverName}__`) || UNREMOVABLE_TOOLS.includes(tool)),
    ) &&
    Array.isArray(servers) &&
    servers.every(server => (server as { name?: unknown } | null)?.name === serverName)
  )
}

export function buildClaudeMcpConfig(mcp: McpServerTarget): Record<string, unknown> {
  const target = assertLoopbackMcpTarget(mcp)
  return {
    mcpServers: {
      [target.serverName]: {
        type: 'http',
        url: target.url,
        headers: {
          Authorization: `Bearer \${${SESSION_TOKEN_VAR}}`,
        },
      },
    },
  }
}

export function buildClaudeLaunchSpec(
  mcp: McpServerTarget,
  options?: AgentCommandOptions & { cwd?: string; mcpConfigPath?: string; systemPromptPath?: string },
): LaunchSpec {
  const target = assertLoopbackMcpTarget(mcp)
  const mcpConfig = buildClaudeMcpConfig(target)
  const mcpConfigPath = options?.mcpConfigPath ?? ''
  const systemPromptPath = options?.systemPromptPath ?? ''
  return {
    agent: 'claude',
    command: options?.command ?? 'claude',
    args: [
      ...(options?.commandArgsPrefix ?? []),
      '--print',
      '--verbose',
      '--input-format',
      'stream-json',
      '--output-format',
      'stream-json',
      '--include-partial-messages',
      '--system-prompt-file',
      systemPromptPath,
      '--tools',
      '',
      '--strict-mcp-config',
      '--mcp-config',
      mcpConfigPath,
      '--restricted',
      '--disable-slash-commands',
      '--no-chrome',
      '--no-session-persistence',
      '--permission-mode',
      'dontAsk',
      '--permission-prompts',
      'none',
      '--allowedTools',
      `mcp__${target.serverName}__*`,
    ],
    cwd: options?.cwd ?? '',
    mcpConfigPath: mcpConfigPath || undefined,
    mcpConfig,
    systemPromptPath: systemPromptPath || undefined,
  }
}

type CommandResult = {
  code: number | null
  stdout: string
  stderr: string
  enoent?: boolean
  einval?: boolean
  timedOut?: boolean
}

function runCommandOutput(
  command: string,
  args: string[],
  env: Record<string, string | undefined>,
  timeoutMs = 5000,
): Promise<CommandResult> {
  return new Promise(resolvePromise => {
    let child: ChildProcess
    try {
      child = spawn(command, args, {
        stdio: ['ignore', 'pipe', 'pipe'],
        env,
        windowsHide: true,
      })
    } catch (err) {
      const code = (err as { code?: string })?.code
      resolvePromise({
        code: null,
        stdout: '',
        stderr: err instanceof Error ? err.message : String(err),
        enoent: code === 'ENOENT',
        einval: code === 'EINVAL',
      })
      return
    }
    let stdout = ''
    let stderr = ''
    let settled = false
    const finish = (result: CommandResult) => {
      if (settled) return
      settled = true
      clearTimeout(timer)
      resolvePromise(result)
    }
    const timer = setTimeout(() => {
      child.kill('SIGKILL')
      finish({ code: null, stdout, stderr, timedOut: true })
    }, timeoutMs)

    child.stdout?.setEncoding('utf8')
    child.stderr?.setEncoding('utf8')
    child.stdout?.on('data', (chunk: string) => {
      stdout += chunk
    })
    child.stderr?.on('data', (chunk: string) => {
      stderr += chunk
    })
    child.once('error', (err: Error & { code?: string }) => {
      finish({
        code: null,
        stdout,
        stderr: err.message,
        enoent: err.code === 'ENOENT',
        einval: err.code === 'EINVAL',
      })
    })
    child.once('close', (code: number | null) => {
      finish({ code, stdout, stderr })
    })
  })
}

// Finds the program and checks its version first, because an old one fails on the options the bridge
// needs with a message that says nothing to the person.
async function prepareClaude(
  options: AgentCommandOptions | undefined,
  env: Record<string, string | undefined>,
): Promise<{ command: string } | { error: AgentError }> {
  const program = resolveAgentCommand('claude', options, env)
  if ('error' in program) return program
  const result = await runCommandOutput(
    program.command,
    [...(options?.commandArgsPrefix ?? []), '--version'],
    env,
    options?.versionCheckTimeoutMs ?? VERSION_CHECK_TIMEOUT_MS,
  )
  if (result.einval) return { error: windowsCmdShimError('claude') }
  if (result.enoent) return { error: agentNotInstalledError('claude') }
  if (result.timedOut) return { error: agentNotRespondingError('claude') }
  if (isOutdated('claude', result.stdout.trim())) {
    return { error: agentOutdatedError('claude', MIN_VERSIONS.claude) }
  }
  return program
}

export async function checkClaudeStatus(options?: AgentCommandOptions): Promise<AgentStatus> {
  const resolved = resolveAccountEnv('claude', options)
  if ('error' in resolved) return { agent: 'claude', available: false, loggedIn: false, error: resolved.error }
  const childEnv = resolved.env
  const program = await prepareClaude(options, childEnv)
  if ('error' in program) return { agent: 'claude', available: false, loggedIn: false, error: program.error }
  const args = [...(options?.commandArgsPrefix ?? []), 'auth', 'status', '--json']
  const result = await runCommandOutput(program.command, args, childEnv)

  let error = result.timedOut ? agentNotRespondingError('claude') : failureError('claude', { cause: 'agent_error' })
  try {
    const parsed = JSON.parse(result.stdout.trim()) as { loggedIn?: boolean; authenticated?: boolean }
    const loggedIn = parsed.loggedIn ?? parsed.authenticated
    if (loggedIn === true) return { agent: 'claude', available: true, loggedIn: true }
    if (loggedIn === false) error = failureError('claude', { cause: 'not_logged_in' })
  } catch {
    // An answer the bridge cannot read does not mean that the person has to sign in.
  }
  return { agent: 'claude', available: true, loggedIn: false, error }
}

export async function startClaudeSession(options: BridgeSessionOptions): Promise<AgentSession> {
  const { serverName } = assertLoopbackMcpTarget(options.mcp)
  const resolved = resolveAccountEnv('claude', options)
  if ('error' in resolved) {
    options.onEvent({ type: 'error', error: resolved.error })
    throw new AgentFailure(resolved.error)
  }
  const childEnv = applyClaudeIsolationEnv(resolved.env)
  const program = await prepareClaude(options, childEnv)
  if ('error' in program) {
    options.onEvent({ type: 'error', error: program.error })
    throw new AgentFailure(program.error)
  }
  const folder = createSessionFolder(options.projectDir)
  const launchSpec = buildClaudeLaunchSpec(options.mcp, {
    ...options,
    command: program.command,
    cwd: folder.cwd,
    mcpConfigPath: folder.writeFile('mcp.json', JSON.stringify(buildClaudeMcpConfig(options.mcp), null, 2)),
    systemPromptPath: folder.writeFile('instructions.txt', AGENT_INSTRUCTIONS),
  })

  let cleaned = false
  const cleanup = () => {
    if (cleaned) return
    cleaned = true
    folder.remove()
  }

  let child: ChildProcess
  try {
    child = spawn(launchSpec.command, launchSpec.args, {
      cwd: launchSpec.cwd,
      // Only this process gets the token; the version check above runs without it.
      env: { ...childEnv, [SESSION_TOKEN_VAR]: options.mcp.token },
      stdio: ['pipe', 'pipe', 'pipe'],
      windowsHide: true,
    })
  } catch (error) {
    cleanup()
    if (isSpawnEinval(error)) {
      const agentErr = windowsCmdShimError('claude')
      options.onEvent({ type: 'error', error: agentErr })
      throw new AgentFailure(agentErr)
    }
    throw error
  }

  await new Promise<void>((resolveSpawn, rejectSpawn) => {
    let settled = false
    const onSpawn = () => {
      if (settled) return
      settled = true
      resolveSpawn()
    }
    const onError = (err: Error & { code?: string }) => {
      if (settled) return
      settled = true
      cleanup()
      if (err.code === 'EINVAL') {
        const agentErr = windowsCmdShimError('claude')
        options.onEvent({ type: 'error', error: agentErr })
        rejectSpawn(new AgentFailure(agentErr))
        return
      }
      if (err.code === 'ENOENT') {
        const agentErr = agentNotInstalledError('claude')
        options.onEvent({ type: 'error', error: agentErr })
        rejectSpawn(new AgentFailure(agentErr))
        return
      }
      rejectSpawn(err)
    }
    child.once('spawn', onSpawn)
    child.once('error', onError)
  })

  const failures = createClaudeFailures()
  const control = createClaudeControl(child)
  const models = createModelSwitch(control, options.modelTimeoutMs)
  // A prompt waits for its model, so nothing runs yet that could be interrupted.
  let changingModel = false
  const toolNamesById = new Map<string, string>()
  let turnText = ''
  let interruptRequested = false
  let stopRequested = false
  let stoppedEmitted = false
  let stderrText = ''
  let isolationConfirmed = false
  let isolationRefused = false
  let isolationTimer: ReturnType<typeof setTimeout> | undefined

  const emitStopped = (reason: 'requested' | 'exited' | 'crashed') => {
    if (stoppedEmitted) return
    stoppedEmitted = true
    options.onEvent({ type: 'stopped', reason })
  }

  // Killed rather than asked to stop: whatever the agent is doing must not go on.
  const refuseIsolation = () => {
    if (isolationRefused || stopRequested) return
    isolationRefused = true
    clearTimeout(isolationTimer)
    options.onEvent({ type: 'error', error: isolationFailedError('claude') })
    child.kill('SIGKILL')
  }

  child.stdin?.on('error', () => {
    // Ignore EPIPE when the child exits while input is in flight.
  })
  child.stderr?.setEncoding('utf8')
  child.stderr?.on('data', (chunk: string) => {
    stderrText += chunk
  })

  const rl = child.stdout ? createInterface({ input: child.stdout, crlfDelay: Infinity }) : null
  rl?.on('line', (line: string) => {
    const trimmed = line.trim()
    if (!trimmed || isolationRefused) return
    let msg: Record<string, unknown>
    try {
      msg = JSON.parse(trimmed) as Record<string, unknown>
    } catch {
      return
    }

    control.onMessage(msg)

    // Sent again on later turns, when the tools may have changed.
    if (msg.type === 'system' && msg.subtype === 'init') {
      if (!isIsolatedInit(msg, serverName)) {
        refuseIsolation()
        return
      }
      isolationConfirmed = true
      clearTimeout(isolationTimer)
      return
    }
    // Hook and plugin notices may precede init, but nothing from the conversation may.
    if (!isolationConfirmed && ['stream_event', 'assistant', 'user', 'result'].includes(String(msg.type))) {
      refuseIsolation()
      return
    }

    if (msg.type === 'rate_limit_event') {
      const warning = failures.onRateLimit(msg)
      if (warning) options.onEvent(usageWarningEvent(warning.resetsAt))
      return
    }

    if (msg.type === 'system' && msg.subtype === 'api_retry') {
      options.onEvent(retryingEvent('claude', failures.onRetry(msg)))
      return
    }

    if (msg.type === 'stream_event') {
      const event = msg.event as {
        type?: string
        delta?: { type?: string; text?: string }
      } | undefined
      if (event?.type === 'content_block_delta' && event.delta?.type === 'text_delta' && typeof event.delta.text === 'string') {
        turnText += event.delta.text
        options.onEvent({ type: 'text_delta', text: event.delta.text })
      }
      return
    }

    if (msg.type === 'assistant') {
      failures.onAssistant(msg)
      const content = (msg.message as { content?: Array<Record<string, unknown>> } | undefined)?.content
      if (Array.isArray(content)) {
        for (const block of content) {
          if (block.type === 'tool_use' && typeof block.id === 'string' && typeof block.name === 'string') {
            toolNamesById.set(block.id, block.name)
            options.onEvent({
              type: 'tool_call',
              id: block.id,
              name: block.name,
              input: block.input ?? {},
            })
          }
        }
      }
      return
    }

    if (msg.type === 'user') {
      const content = (msg.message as { content?: Array<Record<string, unknown>> } | undefined)?.content
      if (Array.isArray(content)) {
        for (const block of content) {
          if (block.type === 'tool_result' && typeof block.tool_use_id === 'string') {
            // After a stop, Claude Code writes a result of its own, for the model to read.
            if (interruptRequested && block.is_error) continue
            options.onEvent({
              type: 'tool_result',
              id: block.tool_use_id,
              name: toolNamesById.get(block.tool_use_id) ?? 'unknown',
              // When the tool failed, only its text comes.
              output: typeof block.content === 'string' ? [{ type: 'text', text: block.content }] : block.content,
              isError: Boolean(block.is_error),
            })
          }
        }
      }
      return
    }

    if (msg.type === 'result') {
      const resultText = typeof msg.result === 'string' ? msg.result : turnText
      // A stopped turn ends with terminal_reason aborted_*, possibly with is_error true. The field is
      // optional, so the person's request decides only when it is missing; otherwise a stop that
      // arrives after the turn ended would hide how that turn really finished.
      const interrupted =
        typeof msg.terminal_reason === 'string'
          ? msg.terminal_reason.startsWith('aborted_')
          : interruptRequested
      turnText = ''
      interruptRequested = false
      if (msg.is_error && !interrupted) {
        options.onEvent({ type: 'error', error: failures.onFailedResult(msg) })
      } else {
        options.onEvent({ type: 'turn_completed', text: resultText, interrupted })
      }
    }
  })

  child.once('close', (code: number | null) => {
    clearTimeout(isolationTimer)
    rl?.close()
    cleanup()
    if (stopRequested) {
      emitStopped('requested')
      return
    }
    if (isolationRefused) {
      emitStopped('exited')
      return
    }
    if (code !== 0 && stderrText.trim().length > 0) {
      options.onEvent({ type: 'error', error: classifyAgentErrorText('claude', stderrText) })
    }
    emitStopped(code === 0 ? 'exited' : 'crashed')
  })

  return {
    agent: 'claude',
    launchSpec,
    async sendPrompt(prompt: string, choice: ModelChoice = {}) {
      if (isolationRefused || !child.stdin || child.stdin.destroyed) {
        throw new AgentFailure(failureError('claude', { cause: 'agent_error' }))
      }
      interruptRequested = false
      if (models.needs(choice)) {
        changingModel = true
        try {
          await models.change(choice, () => child.kill('SIGKILL'))
        } finally {
          changingModel = false
        }
        if (interruptRequested) {
          interruptRequested = false
          options.onEvent({ type: 'turn_completed', text: '', interrupted: true })
          return
        }
      }
      failures.startTurn()
      turnText = ''
      if (!isolationConfirmed && isolationTimer === undefined) {
        isolationTimer = setTimeout(refuseIsolation, options.isolationCheckTimeoutMs ?? ISOLATION_CHECK_TIMEOUT_MS)
      }
      child.stdin.write(`${JSON.stringify({ type: 'user', message: { role: 'user', content: prompt } })}\n`)
    },
    async interrupt() {
      if (!child.stdin || child.stdin.destroyed) return
      interruptRequested = true
      if (changingModel) return
      child.stdin.write(
        `${JSON.stringify({
          type: 'control_request',
          request_id: randomUUID(),
          request: { subtype: 'interrupt' },
        })}\n`,
      )
    },
    async stop() {
      stopRequested = true
      clearTimeout(isolationTimer)
      await endAgent(child)
      rl?.close()
      cleanup()
      emitStopped('requested')
    },
  }
}
