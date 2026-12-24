import { spawn, type ChildProcess } from 'node:child_process'
import { createInterface } from 'node:readline'
import {
  agentNotInstalledError,
  classifyAgentErrorText,
  codexNotReleasedError,
  notLoggedInError,
  windowsCmdShimError,
} from './errors.ts'
import {
  assertLoopbackMcpTarget,
  buildChildEnv,
  createIsolatedWorkspace,
  isSpawnEinval,
  isWindowsBatchShim,
} from './isolation.ts'
import type {
  AgentCommandOptions,
  AgentSession,
  AgentStatus,
  BridgeSessionOptions,
  LaunchSpec,
  McpServerTarget,
} from './types.ts'

const METHOD_NOT_FOUND = -32601

type CodexReply = { result: Record<string, unknown> } | { error: { code: number; message: string } }

// Codex asks to run an MCP tool with an empty form tagged in _meta (openai/codex,
// codex-rs/core/src/mcp_tool_call.rs). A form with fields is a real question that only the person
// could answer, so it does not count as a tool approval even when it carries the tag.
function isOwnToolApproval(params: Record<string, unknown>, allowedServerName: string): boolean {
  const meta = params._meta as Record<string, unknown> | null | undefined
  const schema = params.requestedSchema as { properties?: unknown; required?: unknown } | null | undefined
  const properties = schema?.properties
  return (
    params.serverName === allowedServerName &&
    params.mode === 'form' &&
    meta?.codex_approval_kind === 'mcp_tool_call' &&
    typeof properties === 'object' &&
    properties !== null &&
    Object.keys(properties).length === 0 &&
    (!Array.isArray(schema?.required) || schema.required.length === 0)
  )
}

// Defense in depth (RNF-06): approves only the app's own MCP tools and refuses everything else.
// Each request has its own reply shape: https://learn.chatgpt.com/docs/app-server
function replyToCodexServerRequest(
  method: string,
  params: Record<string, unknown>,
  allowedServerName: string,
): { reply: CodexReply; blocked: boolean } {
  switch (method) {
    case 'mcpServer/elicitation/request':
      // Never sends _meta.persist: a saved approval would outlive this check.
      return isOwnToolApproval(params, allowedServerName)
        ? { reply: { result: { action: 'accept', content: {} } }, blocked: false }
        : { reply: { result: { action: 'decline', content: null } }, blocked: true }
    case 'item/commandExecution/requestApproval':
    case 'item/fileChange/requestApproval':
      return { reply: { result: { decision: 'decline' } }, blocked: true }
    case 'item/permissions/requestApproval':
      // There is no "decline" here: refusing means granting nothing.
      return { reply: { result: { permissions: {}, scope: 'turn' } }, blocked: true }
    default:
      return {
        reply: { error: { code: METHOD_NOT_FOUND, message: `Unsupported request: ${method}` } },
        blocked: true,
      }
  }
}

export function buildCodexLaunchSpec(
  mcp: McpServerTarget,
  options?: AgentCommandOptions & { cwd?: string },
): LaunchSpec {
  const target = assertLoopbackMcpTarget(mcp)
  const cwd = options?.cwd ?? ''
  return {
    agent: 'codex',
    command: options?.command ?? 'codex',
    args: [
      ...(options?.commandArgsPrefix ?? []),
      '-c',
      'features.shell_tool=false',
      '-c',
      'features.unified_exec=false',
      '-c',
      'features.apply_patch_freeform=false',
      '-c',
      'features.web_search_request=false',
      '-c',
      'sandbox_mode="read-only"',
      '-c',
      'approval_policy="on-request"',
      'app-server',
    ],
    cwd,
    threadStartParams: {
      cwd,
      sandbox: 'read-only',
      approvalPolicy: 'on-request',
      sandboxPolicy: {
        type: 'readOnly',
        networkAccess: false,
        access: {
          type: 'restricted',
          includePlatformDefaults: false,
          readableRoots: [],
        },
      },
      config: {
        mcp_servers: {
          [target.serverName]: {
            url: target.url,
            http_headers: {
              Authorization: `Bearer ${target.token}`,
            },
          },
        },
        features: {
          shell_tool: false,
          unified_exec: false,
          apply_patch_freeform: false,
          web_search_request: false,
        },
      },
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

function waitForExit(child: ChildProcess, timeoutMs: number): Promise<void> {
  if (child.exitCode !== null || child.signalCode !== null) return Promise.resolve()
  return new Promise(resolvePromise => {
    const timer = setTimeout(() => {
      child.kill('SIGKILL')
      resolvePromise()
    }, timeoutMs)
    child.once('exit', () => {
      clearTimeout(timer)
      resolvePromise()
    })
  })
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

  const workspace = createIsolatedWorkspace('codex-status')
  const command = options.command ?? 'codex'
  const childEnv = buildChildEnv(options.env)
  if (isWindowsBatchShim(command, childEnv)) {
    workspace.cleanup()
    return {
      agent: 'codex',
      available: false,
      loggedIn: false,
      error: windowsCmdShimError('codex'),
    }
  }
  const args = [...(options.commandArgsPrefix ?? []), 'app-server']

  try {
    let child: ChildProcess
    try {
      child = spawn(command, args, {
        cwd: workspace.path,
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
      // No tool may run during the probe, so no server is allowed.
      (id, method, params) => rpc.respond(id, replyToCodexServerRequest(method, params, '').reply),
    )
    const statusTimeout = setTimeout(() => {
      rpc.failAll('Codex status check timed out')
      child.kill('SIGKILL')
    }, 5000)
    child.once('close', () => {
      clearTimeout(statusTimeout)
      rpc.failAll('Codex exited during status check')
    })

    try {
      await rpc.request('initialize', { clientInfo: { name: 'deejai', version: '0.1.0' } })
      rpc.notify('initialized', {})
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
        error: notLoggedInError('codex'),
      }
    } catch {
      return {
        agent: 'codex',
        available: true,
        loggedIn: false,
        error: notLoggedInError('codex'),
      }
    } finally {
      clearTimeout(statusTimeout)
      rpc.failAll('Status check finished')
      child.stdin?.end()
      await waitForExit(child, 300)
    }
  } finally {
    workspace.cleanup()
  }
}

export async function startCodexSession(options: BridgeSessionOptions): Promise<AgentSession> {
  if (!options.allowUnverifiedCodex) {
    const err = codexNotReleasedError()
    options.onEvent({ type: 'error', error: err })
    throw new Error(err.message)
  }

  const allowedServerName = options.mcp.serverName ?? 'deejai'
  const workspace = createIsolatedWorkspace('codex', options.projectDir)
  const launchSpec = buildCodexLaunchSpec(options.mcp, {
    ...options,
    cwd: workspace.path,
  })

  let cleaned = false
  const cleanup = () => {
    if (cleaned) return
    cleaned = true
    workspace.cleanup()
  }

  const childEnv = buildChildEnv(options.env)
  if (isWindowsBatchShim(launchSpec.command, childEnv)) {
    cleanup()
    const agentErr = windowsCmdShimError('codex')
    options.onEvent({ type: 'error', error: agentErr })
    throw new Error(agentErr.message)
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
      throw new Error(agentErr.message)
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
        rejectSpawn(new Error(agentErr.message))
        return
      }
      if (err.code === 'ENOENT') {
        const agentErr = agentNotInstalledError('codex')
        options.onEvent({ type: 'error', error: agentErr })
        rejectSpawn(new Error(agentErr.message))
        return
      }
      rejectSpawn(err)
    })
  })

  let threadId = ''
  let activeTurnId: string | null = null
  let turnText = ''
  let stopRequested = false
  let stoppedEmitted = false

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
      if (method === 'item/started') {
        const item = params.item as Record<string, unknown> | undefined
        if (item?.type === 'mcpToolCall' && typeof item.id === 'string' && typeof item.tool === 'string') {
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
        if (item?.type === 'mcpToolCall' && typeof item.id === 'string' && typeof item.tool === 'string') {
          options.onEvent({
            type: 'tool_result',
            id: item.id,
            name: item.tool,
            output: item.result,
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
        activeTurnId = null
        const turn = params.turn as { status?: string; error?: { message?: string } } | undefined
        const status = turn?.status
        const completedText = turnText
        turnText = ''
        if (status === 'failed') {
          const message = turn?.error?.message ?? 'Codex turn failed'
          options.onEvent({ type: 'error', error: classifyAgentErrorText('codex', message) })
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
      const { reply, blocked } = replyToCodexServerRequest(method, params, allowedServerName)
      rpc.respond(id, reply)
      if (blocked) {
        options.onEvent({
          type: 'isolation_blocked',
          tool: method,
          reason: 'O deejAi só libera as próprias ferramentas e recusou este pedido do agente (RNF-06).',
        })
      }
    },
  )

  child.once('close', (code: number | null) => {
    rpc.failAll('Codex process exited')
    cleanup()
    if (stopRequested) {
      emitStopped('requested')
      return
    }
    emitStopped(code === 0 ? 'exited' : 'crashed')
  })

  try {
    await rpc.request('initialize', { clientInfo: { name: 'deejai', version: '0.1.0' } })
    rpc.notify('initialized', {})
    const started = (await rpc.request(
      'thread/start',
      launchSpec.threadStartParams,
    )) as { thread?: { id?: string } }
    threadId = started?.thread?.id ?? ''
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
    async sendPrompt(prompt: string) {
      turnText = ''
      const started = (await rpc.request('turn/start', {
        threadId,
        input: [{ type: 'text', text: prompt }],
      })) as { turn?: { id?: string } }
      activeTurnId = started?.turn?.id ?? null
    },
    async interrupt() {
      if (!activeTurnId) return
      await rpc.request('turn/interrupt', { threadId, turnId: activeTurnId })
    },
    async stop() {
      stopRequested = true
      rpc.failAll('Stopped by request')
      if (child.stdin && !child.stdin.destroyed) {
        child.stdin.end()
      }
      await waitForExit(child, 500)
      cleanup()
      emitStopped('requested')
    },
  }
}
