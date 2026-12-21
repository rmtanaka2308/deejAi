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
  threadStartParams: null,
  approvals: [],
}

function flushReport() {
  if (process.env.FAKE_AGENT_REPORT) {
    writeFileSync(process.env.FAKE_AGENT_REPORT, JSON.stringify(report, null, 2), 'utf8')
  }
}

flushReport()

let threadConfig = null
let activeSlowTurnId = null
let turnCounter = 0
const pendingApprovals = new Map()

function requestBridgeApproval(id, method, params) {
  return new Promise(resolve => {
    pendingApprovals.set(String(id), decision => {
      report.approvals.push({ method, params, decision })
      flushReport()
      resolve(decision)
    })
    send({ jsonrpc: '2.0', id, method, params })
  })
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

  if (!msg.method && msg.id !== undefined && pendingApprovals.has(String(msg.id))) {
    const finish = pendingApprovals.get(String(msg.id))
    pendingApprovals.delete(String(msg.id))
    finish(msg.result ?? msg.error)
    return
  }

  if (msg.method === 'initialize') {
    send({ jsonrpc: '2.0', id: msg.id, result: { userAgent: 'fake-codex/0.99.0' } })
    return
  }

  if (msg.method === 'initialized') return

  if (msg.method === 'account/read') {
    const loggedOut = process.env.FAKE_AGENT_AUTH === 'logged_out'
    send({
      jsonrpc: '2.0',
      id: msg.id,
      result: loggedOut
        ? { account: null, requiresOpenaiAuth: true }
        : { account: { type: 'chatgpt' }, requiresOpenaiAuth: false },
    })
    return
  }

  if (msg.method === 'thread/start') {
    report.threadStartParams = msg.params ?? null
    threadConfig = msg.params?.config ?? null
    flushReport()
    send({ jsonrpc: '2.0', id: msg.id, result: { thread: { id: 'thr_fake_1' } } })
    return
  }

  if (msg.method === 'turn/interrupt') {
    send({ jsonrpc: '2.0', id: msg.id, result: {} })
    if (activeSlowTurnId) {
      const turnId = activeSlowTurnId
      activeSlowTurnId = null
      send({
        jsonrpc: '2.0',
        method: 'turn/completed',
        params: { threadId: 'thr_fake_1', turn: { id: turnId, status: 'interrupted' } },
      })
    }
    return
  }

  if (msg.method === 'turn/start') {
    turnCounter += 1
    const turnId = `turn_fake_${turnCounter}`
    send({ jsonrpc: '2.0', id: msg.id, result: { turn: { id: turnId, status: 'inProgress' } } })

    const mode = process.env.FAKE_AGENT_MODE ?? 'tool'
    const text = String(msg.params?.input?.[0]?.text ?? '')

    if (mode === 'out_of_credit') {
      send({
        jsonrpc: '2.0',
        method: 'turn/completed',
        params: {
          threadId: 'thr_fake_1',
          turn: {
            id: turnId,
            status: 'failed',
            error: { message: 'insufficient_quota: usage limit reached for your plan' },
          },
        },
      })
      return
    }

    if (mode === 'slow' || text.includes('[slow]')) {
      activeSlowTurnId = turnId
      send({
        jsonrpc: '2.0',
        method: 'item/agentMessage/delta',
        params: { threadId: 'thr_fake_1', turnId, delta: 'Pensando...' },
      })
      return
    }

    if (mode === 'isolation_probe') {
      void (async () => {
        await requestBridgeApproval('req_cmd_1', 'item/commandExecution/requestApproval', {
          threadId: 'thr_fake_1',
          turnId,
          command: 'cat projeto.json',
        })
        await requestBridgeApproval('req_file_1', 'item/fileChange/requestApproval', {
          threadId: 'thr_fake_1',
          turnId,
          path: 'projeto.json',
        })
        send({
          jsonrpc: '2.0',
          method: 'turn/completed',
          params: { threadId: 'thr_fake_1', turn: { id: turnId, status: 'completed' } },
        })
      })()
      return
    }

    if (mode === 'mcp_approval_probe') {
      void (async () => {
        const customMethod = process.env.FAKE_CODEX_MCP_METHOD || 'item/mcpToolCall/requestApproval'
        const deejaiDecision = await requestBridgeApproval('req_mcp_ok', customMethod, {
          threadId: 'thr_fake_1',
          turnId,
          server: 'deejai',
          tool: 'ping_mix',
        })
        await requestBridgeApproval('req_mcp_other', customMethod, {
          threadId: 'thr_fake_1',
          turnId,
          server: 'outro_servidor',
          tool: 'read_file',
        })
        await requestBridgeApproval('req_perm_1', 'item/permissions/requestApproval', {
          threadId: 'thr_fake_1',
          turnId,
        })
        if (deejaiDecision?.decision === 'accept') {
          await callTestTool()
        }
        send({
          jsonrpc: '2.0',
          method: 'turn/completed',
          params: { threadId: 'thr_fake_1', turn: { id: turnId, status: 'completed' } },
        })
      })()
      return
    }

    void (async () => {
      const itemId = 'item_mcp_1'
      send({
        jsonrpc: '2.0',
        method: 'item/started',
        params: {
          threadId: 'thr_fake_1',
          turnId,
          item: {
            id: itemId,
            type: 'mcpToolCall',
            server: 'deejai',
            tool: 'ping_mix',
            arguments: { label: 'from-codex' },
          },
        },
      })
      const toolReply = await callTestTool()
      send({
        jsonrpc: '2.0',
        method: 'item/completed',
        params: {
          threadId: 'thr_fake_1',
          turnId,
          item: {
            id: itemId,
            type: 'mcpToolCall',
            server: 'deejai',
            tool: 'ping_mix',
            result: toolReply.result,
          },
        },
      })
      send({
        jsonrpc: '2.0',
        method: 'item/agentMessage/delta',
        params: { threadId: 'thr_fake_1', turnId, delta: 'Mixagem conferida ' },
      })
      send({
        jsonrpc: '2.0',
        method: 'item/agentMessage/delta',
        params: { threadId: 'thr_fake_1', turnId, delta: 'pelo Codex.' },
      })
      send({
        jsonrpc: '2.0',
        method: 'turn/completed',
        params: { threadId: 'thr_fake_1', turn: { id: turnId, status: 'completed' } },
      })
    })().catch(error => {
      send({
        jsonrpc: '2.0',
        method: 'turn/completed',
        params: {
          threadId: 'thr_fake_1',
          turn: { id: turnId, status: 'failed', error: { message: String(error?.message ?? error) } },
        },
      })
    })
  }
})
