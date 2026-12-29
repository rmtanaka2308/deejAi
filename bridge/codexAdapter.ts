import { spawn, type ChildProcess } from 'node:child_process'
import { createInterface } from 'node:readline'
import { endAgent } from './agentProcess.ts'
import { codexFailure, type CodexLimits } from './codexFailures.ts'
import {
  AgentFailure,
  agentNotInstalledError,
  agentNotRespondingError,
  agentOutdatedError,
  codexNotReleasedError,
  failureError,
  isolationFailedError,
  retryingEvent,
  windowsCmdShimError,
} from './errors.ts'
import { AGENT_BASE_INSTRUCTIONS, AGENT_BEHAVIOR_INSTRUCTIONS } from './instructions.ts'
import {
  assertLoopbackMcpTarget,
  isSpawnEinval,
  resolveAccountEnv,
} from './isolation.ts'
import { createMcpClient } from './mcpClient.ts'
import { checkChoice, entriesOf, knownEfforts, MODEL_TIMEOUT_MS, readModel } from './models.ts'
import { isOutdated, MIN_VERSIONS, resolveAgentCommand, VERSION_CHECK_TIMEOUT_MS } from './program.ts'
import { createSessionFolder } from './sessionFolder.ts'
import type {
  AgentCommandOptions,
  AgentError,
  AgentModel,
  AgentSession,
  AgentStatus,
  BridgeSessionOptions,
  Effort,
  LaunchSpec,
  McpServerTarget,
  ModelChoice,
} from './types.ts'

const METHOD_NOT_FOUND = -32601

type CodexReply = { result: Record<string, unknown> } | { error: { code: number; message: string } }

const REASONS = {
  isolation_blocked: 'O deejAi só libera as próprias ferramentas e recusou este pedido do agente.',
  unsupported_request: 'O Codex fez um pedido que o deejAi ainda não atende. A conversa continua normalmente.',
}

// Defense in depth (RNF-06): an isolated thread has nothing to ask permission for, so everything is
// refused. Each request has its own reply shape: https://learn.chatgpt.com/docs/app-server
function refuseCodexServerRequest(method: string): { reply: CodexReply; event: keyof typeof REASONS } {
  const event = 'isolation_blocked'
  switch (method) {
    case 'mcpServer/elicitation/request':
      return { reply: { result: { action: 'decline', content: null } }, event }
    case 'item/commandExecution/requestApproval':
    case 'item/fileChange/requestApproval':
      return { reply: { result: { decision: 'decline' } }, event }
    case 'item/permissions/requestApproval':
      // There is no "decline" here: refusing means granting nothing.
      return { reply: { result: { permissions: {}, scope: 'turn' } }, event }
    case 'item/tool/call':
      return { reply: toolReply([{ type: 'text', text: 'Unknown tool.' }], false), event }
    default: {
      const legacyApproval = method === 'execCommandApproval' || method === 'applyPatchApproval'
      return {
        reply: { error: { code: METHOD_NOT_FOUND, message: `Unsupported request: ${method}` } },
        event: legacyApproval ? event : 'unsupported_request',
      }
    }
  }
}

function toolReply(content: Array<Record<string, unknown>>, success: boolean): CodexReply {
  const contentItems = content.map(item => {
    if (item.type === 'text') return { type: 'inputText', text: String(item.text) }
    if (item.type === 'image') {
      return { type: 'inputImage', imageUrl: `data:${item.mimeType};base64,${item.data}` }
    }
    return { type: 'inputText', text: JSON.stringify(item) }
  })
  return { result: { contentItems, success } }
}

// Codex repeats isolatedDynamicTools only when it was applied; versions without it ignore the field.
function isolationError(started: Record<string, unknown> | null): AgentError | null {
  if (!started?.isolatedDynamicTools) return agentOutdatedError('codex', MIN_VERSIONS.codex)
  const sources = started.instructionSources
  const isolated = started.isolatedDynamicTools === true && Array.isArray(sources) && sources.length === 0
  return isolated ? null : isolationFailedError('codex')
}

export function buildCodexLaunchSpec(
  mcp: McpServerTarget,
  options?: AgentCommandOptions & { cwd?: string },
): LaunchSpec {
  assertLoopbackMcpTarget(mcp)
  const cwd = options?.cwd ?? ''
  return {
    agent: 'codex',
    command: options?.command ?? 'codex',
    args: [...(options?.commandArgsPrefix ?? []), 'app-server'],
    cwd,
    // isolatedDynamicTools leaves out the person's instructions and MCP servers and every built-in
    // tool, so the only tools are the ones in dynamicTools, which the bridge runs itself:
    // https://github.com/openai/codex/blob/rust-v0.180.0/codex-rs/app-server/README.md
    threadStartParams: {
      cwd,
      sandbox: 'read-only',
      approvalPolicy: 'on-request',
      ephemeral: true,
      environments: [],
      isolatedDynamicTools: true,
      baseInstructions: AGENT_BASE_INSTRUCTIONS,
      developerInstructions: AGENT_BEHAVIOR_INSTRUCTIONS,
    },
  }
}

type PendingRpc = {
  resolve(value: unknown): void
  reject(err: Error): void
}

function createJsonRpcClient(
  child: ChildProcess,
  onNotification: (method: string, params: Record<string, unknown>) => void,
  onServerRequest: (id: string | number, method: string, params: Record<string, unknown>) => void,
) {
  let nextId = 1
  const pending = new Map<string, PendingRpc>()
  const rl = child.stdout ? createInterface({ input: child.stdout, crlfDelay: Infinity }) : null

  rl?.on('line', (line: string) => {
    const trimmed = line.trim()
    if (!trimmed) return
    let msg: Record<string, unknown>
    try {
      msg = JSON.parse(trimmed) as Record<string, unknown>
    } catch {
      return
    }

    const hasId = msg.id !== undefined && msg.id !== null
    const hasMethod = typeof msg.method === 'string'

    if (hasId && hasMethod) {
      onServerRequest(
        msg.id as string | number,
        msg.method as string,
        (msg.params ?? {}) as Record<string, unknown>,
      )
      return
    }
    if (hasMethod) {
      onNotification(msg.method as string, (msg.params ?? {}) as Record<string, unknown>)
      return
    }
    if (hasId) {
      const key = String(msg.id)
      const entry = pending.get(key)
      if (!entry) return
      pending.delete(key)
      if (msg.error) {
        const errObj = msg.error as { message?: string }
        entry.reject(new Error(errObj.message ?? JSON.stringify(msg.error)))
      } else {
        entry.resolve(msg.result)
      }
    }
  })

  // The app-server protocol omits the "jsonrpc" header on the wire.
  function sendRaw(payload: Record<string, unknown>) {
    if (!child.stdin || child.stdin.destroyed) {
      throw new Error('Codex app-server stdin is closed.')
    }
    child.stdin.write(`${JSON.stringify(payload)}\n`)
  }

  function request(method: string, params?: Record<string, unknown>): Promise<unknown> {
    const id = nextId++
    return new Promise((resolvePromise, rejectPromise) => {
      pending.set(String(id), { resolve: resolvePromise, reject: rejectPromise })
      try {
        sendRaw({ id, method, params: params ?? {} })
      } catch (err) {
        pending.delete(String(id))
        rejectPromise(err instanceof Error ? err : new Error(String(err)))
      }
    })
  }

  function notify(method: string, params?: Record<string, unknown>) {
    sendRaw({ method, params: params ?? {} })
  }

  function respond(id: string | number, reply: CodexReply) {
    sendRaw({ id, ...reply })
  }

  function failAll(reason: string) {
    for (const entry of pending.values()) {
      entry.reject(new Error(reason))
    }
    pending.clear()
    rl?.close()
  }

  return { request, notify, respond, failAll }
}

// Codex says its version when it starts, so it needs no separate run to check it. userAgent begins with
// "<client>/<version> " (openai/codex, codex-rs/login/src/auth/default_client.rs).
async function initializeCodex(
  rpc: ReturnType<typeof createJsonRpcClient>,
  capabilities: Record<string, unknown>,
  timeoutMs = VERSION_CHECK_TIMEOUT_MS,
): Promise<AgentError | null> {
  let timer: ReturnType<typeof setTimeout> | undefined
  const timeout = new Promise<null>(resolveTimeout => {
    timer = setTimeout(() => resolveTimeout(null), timeoutMs)
  })
  const request = rpc.request('initialize', { clientInfo: { name: 'deejai', version: '0.1.0' }, capabilities })
  // The caller closes the process after a timeout, which rejects this request with nobody waiting.
  request.catch(() => {})
  try {
    const reply = (await Promise.race([request, timeout])) as { userAgent?: unknown } | null
    if (!reply) return agentNotRespondingError('codex')
    const version = /^[^/]+\/(\S+)/.exec(String(reply.userAgent))?.[1]
    if (isOutdated('codex', version)) return agentOutdatedError('codex', MIN_VERSIONS.codex)
    rpc.notify('initialized', {})
    return null
  } finally {
    clearTimeout(timer)
  }
}

export async function checkCodexStatus(options?: AgentCommandOptions): Promise<AgentStatus> {
  if (!options?.allowUnverifiedCodex) {
    return {
      agent: 'codex',
      available: false,
      loggedIn: false,
      error: codexNotReleasedError(),
    }
  }

  const resolved = resolveAccountEnv('codex', options)
  if ('error' in resolved) return { agent: 'codex', available: false, loggedIn: false, error: resolved.error }
  const childEnv = resolved.env
  const program = resolveAgentCommand('codex', options, childEnv)
  if ('error' in program) return { agent: 'codex', available: false, loggedIn: false, error: program.error }
  const folder = createSessionFolder()
  const args = [...(options.commandArgsPrefix ?? []), 'app-server']

  try {
    let child: ChildProcess
    try {
      child = spawn(program.command, args, {
        cwd: folder.cwd,
        env: childEnv,
        stdio: ['pipe', 'pipe', 'pipe'],
        windowsHide: true,
      })
    } catch (err) {
      return {
        agent: 'codex',
        available: false,
        loggedIn: false,
        error: isSpawnEinval(err) ? windowsCmdShimError('codex') : agentNotInstalledError('codex'),
      }
    }

    const spawnResult = await new Promise<'ok' | 'enoent' | 'einval' | 'error'>(resolveSpawn => {
      child.once('spawn', () => resolveSpawn('ok'))
      child.once('error', (err: Error & { code?: string }) => {
        if (err.code === 'EINVAL') resolveSpawn('einval')
        else if (err.code === 'ENOENT') resolveSpawn('enoent')
        else resolveSpawn('error')
      })
    })

    if (spawnResult === 'einval') {
      return {
        agent: 'codex',
        available: false,
        loggedIn: false,
        error: windowsCmdShimError('codex'),
      }
    }
    if (spawnResult === 'enoent' || spawnResult === 'error') {
      return {
        agent: 'codex',
        available: false,
        loggedIn: false,
        error: agentNotInstalledError('codex'),
      }
    }

    child.stdin?.on('error', () => {
      // Ignore EPIPE if the child exits during status probe.
    })
    const rpc = createJsonRpcClient(
      child,
      () => {},
      (id, method) => rpc.respond(id, refuseCodexServerRequest(method).reply),
    )
    let statusTimeout: ReturnType<typeof setTimeout> | undefined
    let timedOut = false
    child.once('close', () => {
      clearTimeout(statusTimeout)
      rpc.failAll('Codex exited during status check')
    })

    try {
      const refusal = await initializeCodex(rpc, {}, options.versionCheckTimeoutMs)
      if (refusal) {
        child.kill('SIGKILL')
        return { agent: 'codex', available: false, loggedIn: false, error: refusal }
      }
      statusTimeout = setTimeout(() => {
        timedOut = true
        rpc.failAll('Codex status check timed out')
        child.kill('SIGKILL')
      }, 5000)
      const account = (await rpc.request('account/read', {})) as {
        account?: unknown
        requiresOpenaiAuth?: boolean
      } | null
      // requiresOpenaiAuth describes the active provider: true also for a signed-in account, and
      // false when Codex can run without an OpenAI login.
      if (account && (account.account || account.requiresOpenaiAuth === false)) {
        return { agent: 'codex', available: true, loggedIn: true }
      }
      return {
        agent: 'codex',
        available: true,
        loggedIn: false,
        error: failureError('codex', { cause: 'not_logged_in' }),
      }
    } catch {
      // A question without an answer does not mean that the person has to sign in.
      return {
        agent: 'codex',
        available: true,
        loggedIn: false,
        error: timedOut ? agentNotRespondingError('codex') : failureError('codex', { cause: 'agent_error' }),
      }
    } finally {
      clearTimeout(statusTimeout)
      rpc.failAll('Status check finished')
      await endAgent(child, 300)
    }
  } finally {
    folder.remove()
  }
}

// https://learn.chatgpt.com/docs/app-server#list-models-modellist
export async function listCodexModels(options: AgentCommandOptions = {}): Promise<AgentModel[]> {
  if (!options.allowUnverifiedCodex) return []
  const resolved = resolveAccountEnv('codex', options)
  if ('error' in resolved) return []
  const env = resolved.env
  const program = resolveAgentCommand('codex', options, env)
  if ('error' in program) return []
  const folder = createSessionFolder()
  try {
    const child = spawn(program.command, [...(options.commandArgsPrefix ?? []), 'app-server'], {
      cwd: folder.cwd,
      env,
      stdio: ['pipe', 'pipe', 'ignore'],
      windowsHide: true,
    })
    child.on('error', () => {})
    child.stdin?.on('error', () => {})
    const rpc = createJsonRpcClient(
      child,
      () => {},
      (id, method) => rpc.respond(id, refuseCodexServerRequest(method).reply),
    )
    child.once('close', () => rpc.failAll('Codex exited before saying its models'))
    const timer = setTimeout(() => rpc.failAll('Codex took too long to say its models'), options.modelTimeoutMs ?? MODEL_TIMEOUT_MS)
    try {
      if (await initializeCodex(rpc, {}, options.versionCheckTimeoutMs)) return []
      const reply = (await rpc.request('model/list', { limit: 100, includeHidden: false })) as { data?: unknown } | null
      return entriesOf(reply?.data)
        .filter(entry => entry.hidden !== true)
        .flatMap(entry =>
          readModel(entry.model, entry.displayName, {
            efforts: knownEfforts(entriesOf(entry.supportedReasoningEfforts).map(level => level.reasoningEffort)),
            isDefault: entry.isDefault === true,
            isOld: typeof entry.upgrade === 'string',
          }),
        )
    } finally {
      clearTimeout(timer)
      if (child.pid !== undefined) await endAgent(child, 300)
    }
  } finally {
    folder.remove()
  }
}

export async function startCodexSession(options: BridgeSessionOptions): Promise<AgentSession> {
  if (!options.allowUnverifiedCodex) {
    const err = codexNotReleasedError()
    options.onEvent({ type: 'error', error: err })
    throw new AgentFailure(err)
  }

  const mcp = createMcpClient(assertLoopbackMcpTarget(options.mcp))
  const resolved = resolveAccountEnv('codex', options)
  if ('error' in resolved) {
    options.onEvent({ type: 'error', error: resolved.error })
    throw new AgentFailure(resolved.error)
  }
  const childEnv = resolved.env
  const program = resolveAgentCommand('codex', options, childEnv)
  if ('error' in program) {
    options.onEvent({ type: 'error', error: program.error })
    throw new AgentFailure(program.error)
  }
  const folder = createSessionFolder(options.projectDir)
  const launchSpec = buildCodexLaunchSpec(options.mcp, {
    ...options,
    command: program.command,
    cwd: folder.cwd,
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
      env: childEnv,
      stdio: ['pipe', 'pipe', 'pipe'],
      windowsHide: true,
    })
  } catch (error) {
    cleanup()
    if (isSpawnEinval(error)) {
      const agentErr = windowsCmdShimError('codex')
      options.onEvent({ type: 'error', error: agentErr })
      throw new AgentFailure(agentErr)
    }
    throw error
  }

  await new Promise<void>((resolveSpawn, rejectSpawn) => {
    let settled = false
    child.once('spawn', () => {
      if (settled) return
      settled = true
      resolveSpawn()
    })
    child.once('error', (err: Error & { code?: string }) => {
      if (settled) return
      settled = true
      cleanup()
      if (err.code === 'EINVAL') {
        const agentErr = windowsCmdShimError('codex')
        options.onEvent({ type: 'error', error: agentErr })
        rejectSpawn(new AgentFailure(agentErr))
        return
      }
      if (err.code === 'ENOENT') {
        const agentErr = agentNotInstalledError('codex')
        options.onEvent({ type: 'error', error: agentErr })
        rejectSpawn(new AgentFailure(agentErr))
        return
      }
      rejectSpawn(err)
    })
  })

  let threadId = ''
  // What the conversation opened with, and whether a turn changed it: Codex keeps the change for the next ones.
  let opened: ModelChoice = {}
  let modelChanged = false
  // Codex refuses turn/interrupt until it announces the turn with turn/started, even after replying to
  // turn/start, so a stop asked for in between waits here.
  let activeTurnId: string | null = null
  let turnPending = false
  let waitingStops: Array<() => void> = []
  const announcedTurns = new Set<unknown>()
  let turnText = ''
  // The plan's limits as told in this turn.
  let limits: CodexLimits | null = null
  let stopRequested = false
  let stoppedEmitted = false
  let offeredTools = new Set<string>()
  const toolCalls = new Set<AbortController>()
  // Codex may still report on a turn after it ends; none of that belongs to the next one.
  const finishedTurns = new Set<unknown>()
  // Turns that may not run tools any more. A stopped one can still be asking for them.
  const closedTurns = new Set<unknown>()

  const settleTurn = (turnId: string | null) => {
    activeTurnId = turnId
    turnPending = false
    if (turnId && waitingStops.length > 0) closedTurns.add(turnId)
    for (const resume of waitingStops) resume()
    waitingStops = []
  }

  const cancelToolCalls = () => {
    for (const call of toolCalls) call.abort()
    toolCalls.clear()
  }

  const runTool = async (id: string | number, tool: string, args: unknown) => {
    const call = new AbortController()
    toolCalls.add(call)
    let reply: CodexReply
    try {
      const { content, isError } = await mcp.callTool(tool, args, call.signal)
      reply = toolReply(content, !isError)
    } catch (error) {
      const text = error instanceof Error ? error.message : String(error)
      reply = toolReply([{ type: 'text', text }], false)
    }
    toolCalls.delete(call)
    if (child.stdin && !child.stdin.destroyed) rpc.respond(id, reply)
  }

  const emitStopped = (reason: 'requested' | 'exited' | 'crashed') => {
    if (stoppedEmitted) return
    stoppedEmitted = true
    options.onEvent({ type: 'stopped', reason })
  }

  child.stdin?.on('error', () => {
    // Ignore EPIPE when the child exits while input is in flight.
  })

  const rpc = createJsonRpcClient(
    child,
    (method, params) => {
      if (finishedTurns.has(params.turnId)) return

      if (method === 'turn/started') {
        const { id } = (params.turn ?? {}) as { id?: unknown }
        if (typeof id === 'string') announcedTurns.add(id)
        settleTurn(typeof id === 'string' ? id : null)
        return
      }

      if (method === 'account/rateLimits/updated') {
        limits = (params.rateLimits ?? null) as CodexLimits | null
        return
      }

      // Without willRetry the same error comes again in turn/completed, which is where it is reported.
      if (method === 'error') {
        const { codexErrorInfo } = (params.error ?? {}) as { codexErrorInfo?: unknown }
        if (params.willRetry === true) options.onEvent(retryingEvent('codex', codexFailure(codexErrorInfo, limits)))
        return
      }

      if (method === 'item/started') {
        const item = params.item as Record<string, unknown> | undefined
        if (item?.type === 'dynamicToolCall' && typeof item.id === 'string' && typeof item.tool === 'string') {
          options.onEvent({
            type: 'tool_call',
            id: item.id,
            name: item.tool,
            input: item.arguments ?? {},
          })
        }
        return
      }

      if (method === 'item/completed') {
        const item = params.item as Record<string, unknown> | undefined
        if (item?.type === 'dynamicToolCall' && typeof item.id === 'string' && typeof item.tool === 'string') {
          options.onEvent({
            type: 'tool_result',
            id: item.id,
            name: item.tool,
            output: item.contentItems,
            isError: item.success !== true,
          })
        }
        return
      }

      if (method === 'item/agentMessage/delta' && typeof params.delta === 'string') {
        turnText += params.delta
        options.onEvent({ type: 'text_delta', text: params.delta })
        return
      }

      if (method === 'turn/completed') {
        const turn = params.turn as { id?: string; status?: string; error?: { codexErrorInfo?: unknown } } | undefined
        // A turn can fail before turn/started, and the stop waiting for it needs an answer. The late end
        // of an earlier turn says nothing about the current one, whether it is pending or running.
        const isLate = announcedTurns.has(turn?.id) && turn?.id !== activeTurnId
        if (!isLate) {
          settleTurn(null)
          cancelToolCalls()
        }
        // Without an id, every later notification that has no turnId would look finished too.
        if (typeof turn?.id === 'string') {
          finishedTurns.add(turn.id)
          closedTurns.add(turn.id)
        }
        const status = turn?.status
        const completedText = isLate ? '' : turnText
        if (!isLate) turnText = ''
        if (status === 'failed') {
          options.onEvent({ type: 'error', error: failureError('codex', codexFailure(turn?.error?.codexErrorInfo, limits)) })
          return
        }
        options.onEvent({
          type: 'turn_completed',
          text: completedText,
          interrupted: status === 'interrupted',
        })
      }
    },
    (id, method, params) => {
      if (method === 'item/tool/call' && (stopRequested || closedTurns.has(params.turnId))) {
        // After stop() the input is already closed, so there is nobody to answer.
        if (!stopRequested) rpc.respond(id, toolReply([{ type: 'text', text: 'Stopped by the user.' }], false))
        return
      }
      if (method === 'item/tool/call' && !params.namespace && offeredTools.has(String(params.tool))) {
        void runTool(id, String(params.tool), params.arguments)
        return
      }
      const { reply, event } = refuseCodexServerRequest(method)
      rpc.respond(id, reply)
      const reason = REASONS[event]
      options.onEvent(
        event === 'isolation_blocked' ? { type: event, tool: method, reason } : { type: event, method, reason },
      )
    },
  )

  child.once('close', (code: number | null) => {
    cancelToolCalls()
    settleTurn(null)
    rpc.failAll('Codex process exited')
    cleanup()
    if (stopRequested) {
      emitStopped('requested')
      return
    }
    emitStopped(code === 0 ? 'exited' : 'crashed')
  })

  const refuse = (error: AgentError) => {
    options.onEvent({ type: 'error', error })
    throw new AgentFailure(error)
  }

  try {
    const startError = await initializeCodex(rpc, { experimentalApi: true }, options.versionCheckTimeoutMs)
    if (startError) refuse(startError)
    const tools = await mcp.listTools()
    offeredTools = new Set(tools.map(tool => tool.name))
    const started = (await rpc.request('thread/start', {
      ...launchSpec.threadStartParams,
      dynamicTools: tools.map(({ name, description, inputSchema }) => ({
        type: 'function',
        name,
        description: description ?? '',
        inputSchema,
      })),
    })) as (Record<string, unknown> & { thread?: { id?: string } }) | null
    const refusal = isolationError(started)
    if (refusal) refuse(refusal)
    threadId = started?.thread?.id ?? ''
    opened = { model: started?.model as string | undefined, effort: started?.reasoningEffort as Effort | undefined }
    if (!threadId) {
      throw new Error('Codex app-server did not return a thread id.')
    }
  } catch (error) {
    stopRequested = true
    rpc.failAll('Failed to initialize Codex session')
    child.kill('SIGKILL')
    cleanup()
    throw error
  }

  return {
    agent: 'codex',
    launchSpec,
    async sendPrompt(prompt: string, choice: ModelChoice = {}) {
      checkChoice('codex', choice)
      modelChanged ||= choice.model !== undefined || choice.effort !== undefined
      // JSON leaves out what is undefined. Going back to the default has to name what was there at first.
      const model = modelChanged ? { model: choice.model ?? opened.model, effort: choice.effort ?? opened.effort } : {}
      turnText = ''
      limits = null
      settleTurn(null)
      turnPending = true
      try {
        await rpc.request('turn/start', { threadId, input: [{ type: 'text', text: prompt }], ...model })
      } catch {
        settleTurn(null)
        throw new AgentFailure(failureError('codex', { cause: 'agent_error' }))
      }
    },
    async interrupt() {
      if (turnPending) await new Promise<void>(resume => waitingStops.push(resume))
      const turnId = activeTurnId
      if (!turnId) return
      closedTurns.add(turnId)
      // Sent before the tool's reply, so that Codex does not go on answering with it.
      const interrupted = rpc.request('turn/interrupt', { threadId, turnId })
      cancelToolCalls()
      try {
        await interrupted
      } catch {
        // Codex refuses when the turn has just ended by itself, and then there is nothing left to stop.
        if (activeTurnId === turnId && !stopRequested) {
          throw new AgentFailure(failureError('codex', { cause: 'agent_error' }))
        }
      }
    },
    async stop() {
      stopRequested = true
      cancelToolCalls()
      rpc.failAll('Stopped by request')
      await endAgent(child)
      cleanup()
      emitStopped('requested')
    },
  }
}
