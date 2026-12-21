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

export const DEFAULT_CODEX_MCP_APPROVAL_METHODS = [
  'item/mcpToolCall/requestApproval',
  'mcpServer/elicitation/request',
] as const

const DENIED_CODEX_APPROVAL_METHODS = new Set([
  'item/commandExecution/requestApproval',
  'item/fileChange/requestApproval',
  'item/permissions/requestApproval',
  'execCommandApproval',
  'applyPatchApproval',
])

function extractMcpServerName(params: Record<string, unknown>): string | undefined {
  for (const key of ['server', 'serverName', 'mcpServer']) {
    if (typeof params[key] === 'string' && params[key]) return params[key] as string
  }
  const item = params.item as Record<string, unknown> | undefined
  if (item && typeof item.server === 'string' && item.server) return item.server
  return undefined
}

export function decideCodexServerRequest(
  method: string,
  params: Record<string, unknown>,
  allowedServerName: string,
  mcpApprovalMethods: readonly string[] = DEFAULT_CODEX_MCP_APPROVAL_METHODS,
): { decision: 'accept' | 'decline'; blocked: boolean } {
  if (DENIED_CODEX_APPROVAL_METHODS.has(method)) {
    return { decision: 'decline', blocked: true }
  }
  if (mcpApprovalMethods.includes(method)) {
    const server = extractMcpServerName(params)
    if (server === allowedServerName) {
      return { decision: 'accept', blocked: false }
    }
    return { decision: 'decline', blocked: true }
  }
  // Fail closed on any unrecognized approval/control request.
  return { decision: 'decline', blocked: true }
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
        sendRaw({ jsonrpc: '2.0', id, method, params: params ?? {} })
      } catch (err) {
        pending.delete(String(id))
        rejectPromise(err instanceof Error ? err : new Error(String(err)))
      }
    })
  }

  function notify(method: string, params?: Record<string, unknown>) {
    sendRaw({ jsonrpc: '2.0', method, params: params ?? {} })
  }

  function respond(id: string | number, result: unknown) {
    sendRaw({ jsonrpc: '2.0', id, result })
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
      id => rpc.respond(id, { decision: 'decline' }),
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
      if (account && account.account !== null && account.account !== undefined && account.requiresOpenaiAuth !== true) {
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
  const mcpApprovalMethods = options.codexMcpApprovalMethods ?? DEFAULT_CODEX_MCP_APPROVAL_METHODS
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
      // Defense in depth (RNF-06): block native shell/file/permissions and approve only deejai MCP tools.
      const { decision, blocked } = decideCodexServerRequest(
        method,
        params,
        allowedServerName,
        mcpApprovalMethods,
      )
      rpc.respond(id, { decision })
      if (blocked) {
        options.onEvent({
          type: 'isolation_blocked',
          tool: method,
          reason: 'Acesso nativo a arquivos e terminal bloqueado pelo deejAi (RNF-06).',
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
