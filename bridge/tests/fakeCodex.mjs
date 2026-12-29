// Speaks the protocol described in https://learn.chatgpt.com/docs/app-server, with the field names of
// the public schema (openai/codex, codex-rs/app-server-protocol/schema/typescript).
import { existsSync, writeFileSync } from 'node:fs'
import { createInterface } from 'node:readline'
import { answerAlone, answerCheck, hasLogin } from './fakeCheckAnswers.mjs'

const args = process.argv.slice(2)

function send(payload) {
  process.stdout.write(`${JSON.stringify(payload)}\n`)
}

if (args.includes('--version') || args.includes('-v')) {
  process.stdout.write('codex-cli 0.99.0-fake\n')
  process.exit(0)
}

// One prompt from the command line, without the bridge.
if (args.includes('exec')) {
  process.stdout.write(`${answerAlone(args.at(-1), 'AGENTS.md')}\n`)
  process.exit(0)
}

const report = {
  argv: args,
  cwd: process.cwd(),
  methods: [],
  initializeParams: null,
  threadStartParams: null,
  turnStartParams: null,
  approvals: [],
  framesWithJsonrpcHeader: 0,
  envSnapshot: {
    CODEX_HOME: process.env.CODEX_HOME ?? null,
  },
}

function flushReport() {
  if (process.env.FAKE_AGENT_REPORT) {
    writeFileSync(process.env.FAKE_AGENT_REPORT, JSON.stringify(report, null, 2), 'utf8')
  }
}

flushReport()

const variant = process.env.FAKE_CODEX_ISOLATION ?? 'ok'
// thread/start fields marked #[experimental] in app-server-protocol/src/protocol/v2/thread.rs
const EXPERIMENTAL_THREAD_FIELDS = ['environments', 'isolatedDynamicTools', 'dynamicTools']
let activeSlowTurnId = null
let lateToolTurnId = null
let lateEndTurnId = null
let turnCounter = 0
// For each prompt, the exact notifications to send, or one of these steps:
//   { refuse }           answers turn/start with this error
//   { complete, error }  ends the turn with this status
//   'wait_for_stop'      leaves the turn running until turn/interrupt
//   'end_before_stop'    ends the turn right before turn/interrupt arrives, which is then refused
//   'hold_end'           answers turn/interrupt but keeps the end of the turn for later
//   'end_held'           sends the end that was kept
const scriptedTurns = JSON.parse(process.env.FAKE_AGENT_TURNS ?? '[]')
let heldTurnId = null
let endingTurnId = null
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

function runScript(requestId, turnId, script) {
  if (script[0]?.refuse) {
    send({ id: requestId, error: { code: -32600, message: script[0].refuse } })
    return
  }
  const turn = { id: turnId, items: [], status: 'inProgress', error: null }
  send({ id: requestId, result: { turn } })
  send({ method: 'turn/started', params: { threadId: THREAD_ID, turn } })
  for (const step of script) {
    if (step === 'wait_for_stop') activeSlowTurnId = turnId
    else if (step === 'end_before_stop') endingTurnId = turnId
    else if (step === 'hold_end') heldTurnId = turnId
    else if (step === 'end_held') completeTurn(heldTurnId, 'interrupted')
    else if (step.complete) completeTurn(turnId, step.complete, step.error)
    else send({ method: step.method, params: { threadId: THREAD_ID, turnId, ...step.params } })
  }
}

async function gateOpen() {
  while (!existsSync(process.env.FAKE_AGENT_GATE)) await new Promise(done => setTimeout(done, 10))
}

// The client runs its own tools: Codex asks with item/tool/call and reports a dynamicToolCall item.
async function callTestTool(turnId, label) {
  const base = {
    id: `call_${turnId}`,
    type: 'dynamicToolCall',
    namespace: null,
    tool: 'ping_mix',
    arguments: { label },
    contentItems: null,
    success: null,
    durationMs: null,
  }
  send({
    method: 'item/started',
    params: { threadId: THREAD_ID, turnId, item: { ...base, status: 'inProgress' } },
  })
  const reply = await requestBridgeApproval(`req_tool_${turnId}`, 'item/tool/call', {
    turnId,
    callId: base.id,
    namespace: null,
    tool: base.tool,
    arguments: base.arguments,
  })
  const success = reply?.success === true
  send({
    method: 'item/completed',
    params: {
      threadId: THREAD_ID,
      turnId,
      item: {
        ...base,
        status: success ? 'completed' : 'failed',
        contentItems: reply?.contentItems ?? null,
        success,
      },
    },
  })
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

  if (msg.method) report.methods.push(msg.method)

  if (msg.method === 'initialize') {
    report.initializeParams = msg.params ?? null
    if (variant === 'hang') return
    send({ id: msg.id, result: { userAgent: `deejai/${variant === 'old_version' ? '0.179.0' : '0.180.0'} (Linux 6; x86_64) fake (deejai; 0.1.0)`, codexHome: '/fake', platformFamily: 'unix', platformOs: 'linux' } })
    return
  }

  if (msg.method === 'initialized') return

  if (msg.method === 'account/read' && process.env.FAKE_AGENT_AUTH === 'unreadable') {
    send({ id: msg.id, error: { code: -32603, message: 'Unexpected failure' } })
    return
  }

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
    const auth = process.env.FAKE_AGENT_AUTH ?? 'chatgpt'
    const byFolder = hasLogin(process.env.CODEX_HOME) ? 'chatgpt' : 'logged_out'
    send({ id: msg.id, result: accounts[auth === 'by_folder' ? byFolder : auth] })
    return
  }

  // https://learn.chatgpt.com/docs/app-server#list-models-modellist
  if (msg.method === 'model/list') {
    if (process.env.FAKE_CODEX_MODELS === 'error') {
      send({ id: msg.id, error: { code: -32600, message: 'modelProviderNotConfigured' } })
      return
    }
    const model = (id, displayName, efforts, extra = {}) => ({
      id, model: id, displayName, hidden: false, isDefault: false, defaultReasoningEffort: 'medium',
      supportedReasoningEfforts: efforts.map(reasoningEffort => ({ reasoningEffort, description: '' })), ...extra,
    })
    send({ id: msg.id, result: { nextCursor: null, data: [
      model('gpt-6.1-sol', 'GPT-6.1 Sol', ['low', 'medium', 'high', 'ultra'], { isDefault: true }),
      model('gpt-5.5', 'GPT-5.5', ['low', 'medium'], { upgrade: 'gpt-6.1-sol' }),
      model('gpt-oculto', 'Oculto', ['low'], { hidden: true }),
    ] } })
    return
  }

  if (msg.method === 'thread/start') {
    const params = msg.params ?? {}
    report.threadStartParams = params
    flushReport()
    const reject = message => send({ id: msg.id, error: { code: -32600, message } })
    const experimental = EXPERIMENTAL_THREAD_FIELDS.find(field => field in params)
    if (experimental && report.initializeParams?.capabilities?.experimentalApi !== true) {
      reject(`thread/start.${experimental} requires experimentalApi capability`)
      return
    }
    if (params.isolatedDynamicTools && !(params.baseInstructions && params.developerInstructions)) {
      reject('isolated dynamic tools require explicit baseInstructions and developerInstructions')
      return
    }
    // The field comes back only when it was applied; older servers ignore it.
    const applied = {
      ok: params.isolatedDynamicTools === true ? { isolatedDynamicTools: true } : {},
      isolation_ignored: {},
      isolation_unknown_format: { isolatedDynamicTools: 'true' },
      personal_instructions: { isolatedDynamicTools: true },
    }[variant]
    send({
      id: msg.id,
      result: {
        ...applied,
        // What the person has in the settings of Codex, which may not be the one that the list calls the default.
        model: 'gpt-da-pessoa',
        reasoningEffort: 'high',
        thread: { id: THREAD_ID, ephemeral: params.ephemeral === true },
        instructionSources: variant === 'personal_instructions' ? ['/fake/AGENTS.md'] : [],
        sandbox: { type: 'readOnly', networkAccess: false },
      },
    })
    return
  }

  if (msg.method === 'turn/interrupt') {
    if (endingTurnId) completeTurn(endingTurnId, 'completed')
    endingTurnId = null
    // The id in the turn/start reply is not enough: the turn has to be running
    // (codex-rs/app-server/src/request_processors/turn_processor.rs, turn_interrupt_inner).
    if (!activeSlowTurnId || msg.params?.turnId !== activeSlowTurnId) {
      send({ id: msg.id, error: { code: -32600, message: 'no active turn to interrupt' } })
      return
    }
    send({ id: msg.id, result: {} })
    const turnId = activeSlowTurnId
    activeSlowTurnId = null
    if (turnId === lateToolTurnId) {
      // Codex can have more tools in line when the stop arrives, and may even ask after the end.
      lateToolTurnId = null
      void callTestTool(turnId, 'atrasada')
        .then(() => completeTurn(turnId, 'interrupted'))
        .then(() => callTestTool(turnId, 'atrasada'))
      return
    }
    // The reply to turn/interrupt and the end of the turn are two messages, so a new turn/start can
    // reach Codex in between. Here the end waits for it.
    if (turnId === lateEndTurnId || turnId === heldTurnId) return
    completeTurn(turnId, 'interrupted')
    return
  }

  if (msg.method === 'turn/start') {
    turnCounter += 1
    report.turnStartParams = msg.params ?? null
    report.turns = [...(report.turns ?? []), msg.params ?? null]
    flushReport()
    const turnId = `turn_fake_${turnCounter}`
    const script = scriptedTurns.shift()
    if (script) {
      runScript(msg.id, turnId, script)
      return
    }
    const mode = process.env.FAKE_AGENT_MODE ?? 'tool'
    const text = String(msg.params?.input?.[0]?.text ?? '')
    const turn = { id: turnId, items: [], status: 'inProgress', error: null }
    const reply = () => {
      send({ id: msg.id, result: { turn } })
      if (lateEndTurnId) completeTurn(lateEndTurnId, 'interrupted')
      lateEndTurnId = null
    }
    const announce = () => send({ method: 'turn/started', params: { threadId: THREAD_ID, turn } })

    if (text.includes('[gate_reply]') || text.includes('[gate_started]')) {
      // Holds the turn where the test wants it, and then leaves it running until turn/interrupt.
      void (async () => {
        if (text.includes('[gate_reply]')) await gateOpen()
        reply()
        if (text.includes('[gate_started]')) await gateOpen()
        activeSlowTurnId = turnId
        announce()
      })()
      return
    }
    if (text.includes('[fails_unannounced]')) {
      reply()
      void gateOpen().then(() => completeTurn(turnId, 'failed', { message: 'stream disconnected' }))
      return
    }
    reply()
    announce()

    if (mode === 'check' || mode === 'check_unisolated') {
      void (async () => {
        const { label, pieces, waits, tool } = answerCheck(text, mode === 'check_unisolated')
        if (waits || label === 'lento') activeSlowTurnId = turnId
        if (label) await callTestTool(turnId, label)
        // Stopped in the middle of the tool: turn/interrupt has already ended the turn.
        if (label === 'lento') return
        if (tool) {
          const item = { type: tool.codex, id: `item_${turnId}`, status: 'inProgress' }
          send({ method: 'item/started', params: { threadId: THREAD_ID, turnId, item } })
        }
        for (const delta of pieces) {
          send({ method: 'item/agentMessage/delta', params: { threadId: THREAD_ID, turnId, itemId: 'item_msg_1', delta } })
        }
        if (!waits) completeTurn(turnId, 'completed')
      })()
      return
    }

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

    if (text.includes('[late_end]')) {
      activeSlowTurnId = turnId
      lateEndTurnId = turnId
      send({ method: 'item/agentMessage/delta', params: { threadId: THREAD_ID, turnId, delta: 'Pensando...' } })
      return
    }

    if (text.includes('[late_tool]')) {
      activeSlowTurnId = turnId
      lateToolTurnId = turnId
      send({ method: 'item/agentMessage/delta', params: { threadId: THREAD_ID, turnId, delta: 'Pensando...' } })
      return
    }

    if (text.includes('[no_turn_id]')) {
      completeTurn(undefined, 'completed')
      return
    }

    if (text.includes('[slow_tool]')) {
      // Left running on purpose: only turn/interrupt ends this turn.
      activeSlowTurnId = turnId
      void callTestTool(turnId, 'lento')
      return
    }

    if (mode === 'failed_tool' || mode === 'tool_error') {
      void callTestTool(turnId, mode === 'failed_tool' ? 'falha' : 'erro').then(() => completeTurn(turnId, 'completed'))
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

    if (mode === 'request_probe') {
      void (async () => {
        // The bridge gives Codex no MCP server, so any of these comes from outside, even one that
        // borrows the app's name.
        for (const serverName of ['deejai', 'outro_servidor']) {
          await requestBridgeApproval(
            `req_mcp_${serverName}`,
            'mcpServer/elicitation/request',
            toolApprovalParams(turnId, serverName, 'read_file'),
          )
        }
        await requestBridgeApproval('req_perm_1', 'item/permissions/requestApproval', {
          turnId,
          itemId: 'item_perm_1',
          environmentId: null,
          startedAtMs: 0,
          cwd: process.cwd(),
          reason: null,
          permissions: { network: { enabled: true }, fileSystem: null },
        })
        await requestBridgeApproval('req_tool_other', 'item/tool/call', {
          turnId,
          callId: 'call_other',
          namespace: null,
          tool: 'read_file',
          arguments: { path: 'projeto.json' },
        })
        // Legacy approvals still listed in the schema, a question for the person, and a request
        // that does not exist.
        for (const method of [
          'execCommandApproval',
          'applyPatchApproval',
          'item/tool/requestUserInput',
          'item/desconhecido/request',
        ]) {
          await requestBridgeApproval(`req_${method}`, method, { turnId })
        }
        completeTurn(turnId, 'completed')
      })()
      return
    }

    void (async () => {
      await callTestTool(turnId, 'from-codex')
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
rl.on('close', () => {
  if (lateToolTurnId) void callTestTool(lateToolTurnId, 'atrasada')
})
