// Speaks the protocol described in https://learn.chatgpt.com/docs/app-server, with the field names of
// the public schema (openai/codex, codex-rs/app-server-protocol/schema/typescript).
import { writeFileSync } from 'node:fs'
import { createInterface } from 'node:readline'

const args = process.argv.slice(2)

function send(payload) {
  process.stdout.write(`${JSON.stringify(payload)}\n`)
}

if (args.includes('--version') || args.includes('-v')) {
  process.stdout.write('codex-cli 0.99.0-fake\n')
  process.exit(0)
}

const report = {
  argv: args,
  cwd: process.cwd(),
  initializeParams: null,
  threadStartParams: null,
  turnStartParams: null,
  approvals: [],
  framesWithJsonrpcHeader: 0,
}

function flushReport() {
  if (process.env.FAKE_AGENT_REPORT) {
    writeFileSync(process.env.FAKE_AGENT_REPORT, JSON.stringify(report, null, 2), 'utf8')
  }
}

flushReport()

let threadConfig = null
const variant = process.env.FAKE_CODEX_ISOLATION ?? 'ok'
// What the person already has in their own config.toml, including a credential.
const personalServers = {
  pessoal: { command: 'servidor-pessoal', env: { API_TOKEN: 'segredo-da-pessoa' } },
}
// thread/start fields marked #[experimental] in app-server-protocol/src/protocol/v2/thread.rs
const EXPERIMENTAL_THREAD_FIELDS = ['permissions', 'environments']
let activeSlowTurnId = null
let turnCounter = 0
const pendingApprovals = new Map()
const THREAD_ID = 'thr_fake_1'

function requestBridgeApproval(id, method, params) {
  return new Promise(resolve => {
    pendingApprovals.set(String(id), reply => {
      report.approvals.push({ method, params, decision: reply.result, error: reply.error })
      flushReport()
      send({ method: 'serverRequest/resolved', params: { threadId: THREAD_ID, requestId: id } })
      resolve(reply.result)
    })
    send({ id, method, params: { threadId: THREAD_ID, ...params } })
  })
}

// Codex asks to run an MCP tool with an empty form tagged in _meta (core/src/mcp_tool_call.rs).
function toolApprovalParams(turnId, serverName, toolName) {
  return {
    turnId,
    serverName,
    environmentId: null,
    mode: 'form',
    _meta: { codex_approval_kind: 'mcp_tool_call', persist: ['session', 'always'], tool_name: toolName },
    message: `Allow the ${serverName} MCP server to run tool "${toolName}"?`,
    requestedSchema: { type: 'object', properties: {} },
  }
}

function completeTurn(id, status, error = null) {
  send({
    method: 'turn/completed',
    params: { threadId: THREAD_ID, turn: { id, items: [], itemsView: 'notLoaded', status, error } },
  })
}

function mcpToolCallItem(fields) {
  return {
    id: 'item_mcp_1',
    type: 'mcpToolCall',
    server: 'deejai',
    tool: 'ping_mix',
    arguments: { label: 'from-codex' },
    result: null,
    error: null,
    ...fields,
  }
}

async function callTestTool() {
  const server = threadConfig?.mcp_servers?.deejai
  if (!server?.url) throw new Error('Missing deejai MCP server config in thread/start')
  const headers = { 'content-type': 'application/json', ...(server.http_headers ?? {}) }
  if (server.bearer_token && !headers.Authorization) {
    headers.Authorization = `Bearer ${server.bearer_token}`
  }
  const response = await fetch(server.url, {
    method: 'POST',
    headers,
    body: JSON.stringify({
      jsonrpc: '2.0',
      id: 1,
      method: 'tools/call',
      params: { name: 'ping_mix', arguments: { label: 'from-codex' } },
    }),
  })
  if (!response.ok) throw new Error(`MCP HTTP ${response.status}`)
  return await response.json()
}

const rl = createInterface({ input: process.stdin, crlfDelay: Infinity })
rl.on('line', line => {
  const trimmed = line.trim()
  if (!trimmed) return
  const msg = JSON.parse(trimmed)
  if ('jsonrpc' in msg) {
    report.framesWithJsonrpcHeader += 1
    flushReport()
  }

  if (!msg.method && msg.id !== undefined && pendingApprovals.has(String(msg.id))) {
    const finish = pendingApprovals.get(String(msg.id))
    pendingApprovals.delete(String(msg.id))
    finish(msg)
    return
  }

  if (msg.method === 'initialize') {
    report.initializeParams = msg.params ?? null
    send({ id: msg.id, result: { userAgent: 'fake-codex/0.99.0', codexHome: '/fake', platformFamily: 'unix', platformOs: 'linux' } })
    return
  }

  if (msg.method === 'initialized') return

  if (msg.method === 'account/read') {
    // requiresOpenaiAuth describes the provider, not the login: it stays true for a signed-in account.
    const accounts = {
      logged_out: { account: null, requiresOpenaiAuth: true },
      api_key: { account: { type: 'apiKey' }, requiresOpenaiAuth: true },
      other_provider: { account: null, requiresOpenaiAuth: false },
      chatgpt: {
        account: { type: 'chatgpt', email: 'user@example.com', planType: 'pro' },
        requiresOpenaiAuth: true,
      },
    }
    send({ id: msg.id, result: accounts[process.env.FAKE_AGENT_AUTH ?? 'chatgpt'] })
    return
  }

  if (msg.method === 'config/read') {
    if (variant === 'config_unreadable') {
      send({ id: msg.id, error: { code: -32603, message: 'config unavailable' } })
      return
    }
    const config = variant === 'personal_server' ? { mcp_servers: personalServers } : { mcp_servers: {} }
    send({ id: msg.id, result: { config, origins: {}, layers: null } })
    return
  }

  if (msg.method === 'thread/start') {
    report.threadStartParams = msg.params ?? null
    threadConfig = msg.params?.config ?? null
    flushReport()
    const experimental = EXPERIMENTAL_THREAD_FIELDS.find(field => field in (msg.params ?? {}))
    if (experimental && report.initializeParams?.capabilities?.experimentalApi !== true) {
      const message = `thread/start.${experimental} requires experimentalApi capability`
      send({ id: msg.id, error: { code: -32600, message } })
      return
    }
    const profile = variant === 'profile_ignored' ? null : (msg.params?.permissions ?? null)
    send({
      id: msg.id,
      result: {
        thread: { id: THREAD_ID, ephemeral: msg.params?.ephemeral === true },
        instructionSources: variant === 'personal_instructions' ? ['/fake/AGENTS.md'] : [],
        sandbox: { type: 'readOnly', networkAccess: false },
        activePermissionProfile: profile && { id: profile, extends: null },
      },
    })
    return
  }

  if (msg.method === 'mcpServerStatus/list') {
    if (variant === 'status_unsupported') {
      send({ id: msg.id, error: { code: -32601, message: 'Method not found' } })
      return
    }
    if (variant === 'status_unknown_format') {
      send({ id: msg.id, result: { servers: 'deejai' } })
      return
    }
    // Extra servers come on the second page, so reading only the first one is not enough.
    if (!msg.params?.cursor) {
      const own = { name: 'deejai', runtimeStatus: 'connected', tools: { ping_mix: { name: 'ping_mix' } } }
      send({ id: msg.id, result: { data: [own], nextCursor: '1' } })
      return
    }
    const data = []
    if (variant === 'extra_server') {
      data.push({ name: 'codex_apps', runtimeStatus: 'connected', tools: { read_mail: { name: 'read_mail' } } })
    }
    if (variant === 'personal_server') {
      // A disabled server stays in the list, with no tools.
      const disabled = threadConfig?.mcp_servers?.pessoal?.enabled === false
      data.push({
        name: 'pessoal',
        runtimeStatus: disabled ? 'disabled' : 'connected',
        tools: disabled ? {} : { read_file: { name: 'read_file' } },
      })
    }
    send({ id: msg.id, result: { data, nextCursor: null } })
    return
  }

  if (msg.method === 'turn/interrupt') {
    send({ id: msg.id, result: {} })
    if (activeSlowTurnId) {
      const turnId = activeSlowTurnId
      activeSlowTurnId = null
      completeTurn(turnId, 'interrupted')
    }
    return
  }

  if (msg.method === 'turn/start') {
    turnCounter += 1
    report.turnStartParams = msg.params ?? null
    flushReport()
    const turnId = `turn_fake_${turnCounter}`
    send({ id: msg.id, result: { turn: { id: turnId, status: 'inProgress' } } })

    const mode = process.env.FAKE_AGENT_MODE ?? 'tool'
    const text = String(msg.params?.input?.[0]?.text ?? '')

    if (mode === 'out_of_credit') {
      const error = {
        message: "You've hit your usage limit. Try again at 3:45 PM.",
        codexErrorInfo: 'usageLimitExceeded',
        additionalDetails: null,
      }
      send({ method: 'error', params: { threadId: THREAD_ID, turnId, willRetry: false, error } })
      completeTurn(turnId, 'failed', error)
      return
    }

    if (mode === 'slow' || text.includes('[slow]')) {
      activeSlowTurnId = turnId
      send({
        method: 'item/agentMessage/delta',
        params: { threadId: THREAD_ID, turnId, delta: 'Pensando...' },
      })
      return
    }

    if (mode === 'failed_tool') {
      const failed = { status: 'failed', error: { message: 'faixa não encontrada' } }
      send({ method: 'item/completed', params: { threadId: THREAD_ID, turnId, item: mcpToolCallItem(failed) } })
      completeTurn(turnId, 'completed')
      return
    }

    if (mode === 'isolation_probe') {
      void (async () => {
        await requestBridgeApproval('req_cmd_1', 'item/commandExecution/requestApproval', {
          turnId,
          itemId: 'item_cmd_1',
          command: 'cat projeto.json',
          cwd: process.cwd(),
        })
        await requestBridgeApproval('req_file_1', 'item/fileChange/requestApproval', {
          turnId,
          itemId: 'item_file_1',
          reason: 'projeto.json',
        })
        completeTurn(turnId, 'completed')
      })()
      return
    }

    if (mode === 'mcp_approval_probe') {
      void (async () => {
        const elicitation = 'mcpServer/elicitation/request'
        const approval = await requestBridgeApproval(
          'req_mcp_ok',
          elicitation,
          toolApprovalParams(turnId, 'deejai', 'ping_mix'),
        )
        await requestBridgeApproval(
          'req_mcp_other',
          elicitation,
          toolApprovalParams(turnId, 'outro_servidor', 'read_file'),
        )
        // A real question from the app's own server: nobody has answered it, so it cannot be accepted.
        await requestBridgeApproval('req_form_1', elicitation, {
          turnId,
          serverName: 'deejai',
          environmentId: null,
          mode: 'form',
          _meta: null,
          message: 'Qual faixa?',
          requestedSchema: { type: 'object', properties: { track: { type: 'string' } }, required: ['track'] },
        })
        // The tool-approval tag does not turn a form with fields into an approval.
        await requestBridgeApproval('req_form_2', elicitation, {
          ...toolApprovalParams(turnId, 'deejai', 'ping_mix'),
          requestedSchema: { type: 'object', properties: { track: { type: 'string' } } },
        })
        await requestBridgeApproval('req_perm_1', 'item/permissions/requestApproval', {
          turnId,
          itemId: 'item_perm_1',
          environmentId: null,
          startedAtMs: 0,
          cwd: process.cwd(),
          reason: null,
          permissions: { network: { enabled: true }, fileSystem: null },
        })
        // Legacy approvals still listed in the schema, plus a request that does not exist.
        for (const method of ['execCommandApproval', 'applyPatchApproval', 'item/desconhecido/request']) {
          await requestBridgeApproval(`req_${method}`, method, { turnId })
        }
        // Like Codex, anything without a valid action counts as a refusal.
        if (approval?.action === 'accept') await callTestTool()
        completeTurn(turnId, 'completed')
      })()
      return
    }

    void (async () => {
      send({
        method: 'item/started',
        params: { threadId: THREAD_ID, turnId, item: mcpToolCallItem({ status: 'inProgress' }) },
      })
      const toolReply = await callTestTool()
      send({
        method: 'item/completed',
        params: {
          threadId: THREAD_ID,
          turnId,
          item: mcpToolCallItem({
            status: 'completed',
            result: { content: toolReply.result.content, structuredContent: null, _meta: null },
          }),
        },
      })
      for (const delta of ['Mixagem conferida ', 'pelo Codex.']) {
        send({
          method: 'item/agentMessage/delta',
          params: { threadId: THREAD_ID, turnId, itemId: 'item_msg_1', delta },
        })
      }
      completeTurn(turnId, 'completed')
    })().catch(error => {
      completeTurn(turnId, 'failed', {
        message: String(error?.message ?? error),
        codexErrorInfo: 'other',
        additionalDetails: null,
      })
    })
  }
})
