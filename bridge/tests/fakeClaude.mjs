// Speaks the stream-json format described in
// https://code.claude.com/docs/en/headless and https://code.claude.com/docs/en/agent-sdk/typescript
import { randomUUID } from 'node:crypto'
import { appendFileSync, existsSync, readFileSync, writeFileSync } from 'node:fs'
import { createInterface } from 'node:readline'
import { answerAlone, answerCheck, hasLogin } from './fakeCheckAnswers.mjs'
import { startLingeringChild } from './lingeringChild.mjs'

const args = process.argv.slice(2)

function writeJsonLine(payload) {
  process.stdout.write(`${JSON.stringify(payload)}\n`)
}

if (args.includes('--version') || args.includes('-v')) {
  if (process.env.FAKE_AGENT_VERSION === 'hang') {
    await new Promise(resolve => setTimeout(resolve, 20_000))
  }
  if (process.env.FAKE_AGENT_REPORT && process.env.DEEJAI_SESSION) {
    writeFileSync(`${process.env.FAKE_AGENT_REPORT}.version-check`, '')
  }
  process.stdout.write(`${process.env.FAKE_AGENT_VERSION ?? '2.1.353 (Claude Code)'}\n`)
  process.exit(0)
}

if (process.env.FAKE_AGENT_MODE === 'no_shell') {
  // https://code.claude.com/docs/en/troubleshoot-install
  process.stderr.write('Claude Code on Windows requires either Git for Windows (for bash) or PowerShell\n')
  process.exit(1)
}

if (args[0] === 'auth' && args[1] === 'status') {
  if (process.env.FAKE_AGENT_AUTH === 'unreadable') {
    process.stdout.write('Unexpected failure\n')
    process.exit(2)
  }
  const byFolder = process.env.FAKE_AGENT_AUTH === 'by_folder'
  const loggedOut = process.env.FAKE_AGENT_AUTH === 'logged_out' || (byFolder && !hasLogin(process.env.CLAUDE_CONFIG_DIR))
  writeJsonLine(
    loggedOut
      ? { loggedIn: false, authMethod: 'none' }
      : { loggedIn: true, authMethod: 'claude.ai' },
  )
  process.exit(loggedOut ? 1 : 0)
}

// One prompt from the command line, without the bridge.
if (args[0] === '-p') {
  process.stdout.write(`${answerAlone(args.at(-1), 'CLAUDE.md')}\n`)
  process.exit(0)
}

// ${VAR} is replaced by the variable's value, or by nothing when its name is a credential's, such as
// NPM_TOKEN: https://code.claude.com/docs/en/mcp#environment-variable-expansion-in-mcp-json
function expandVariables(_key, value) {
  if (typeof value !== 'string') return value
  return value.replace(/\$\{(\w+)\}/g, (reference, name) =>
    /TOKEN/i.test(name) ? '' : (process.env[name] ?? reference),
  )
}

const mcpConfigIndex = args.indexOf('--mcp-config')
let mcpConfig = null
if (mcpConfigIndex >= 0 && args[mcpConfigIndex + 1]) {
  const value = args[mcpConfigIndex + 1]
  mcpConfig = value.trim().startsWith('{')
    ? JSON.parse(value, expandVariables)
    : JSON.parse(readFileSync(value, 'utf8'), expandVariables)
}

const systemPromptFileIndex = args.indexOf('--system-prompt-file')
let systemPrompt = null
if (systemPromptFileIndex >= 0 && args[systemPromptFileIndex + 1]) {
  systemPrompt = readFileSync(args[systemPromptFileIndex + 1], 'utf8')
}

if (process.env.FAKE_AGENT_REPORT) {
  writeFileSync(
    process.env.FAKE_AGENT_REPORT,
    JSON.stringify(
      {
        argv: args,
        cwd: process.cwd(),
        mcpConfig,
        systemPrompt,
        versionCheckSawSession: existsSync(`${process.env.FAKE_AGENT_REPORT}.version-check`),
        envSnapshot: {
          CLAUDECODE: process.env.CLAUDECODE ?? null,
          CLAUDE_CODE_ENTRYPOINT: process.env.CLAUDE_CODE_ENTRYPOINT ?? null,
          CLAUDE_CODE_SESSION_ID: process.env.CLAUDE_CODE_SESSION_ID ?? null,
          CLAUDE_CONFIG_DIR: process.env.CLAUDE_CONFIG_DIR ?? null,
          CLAUDE_CODE_OAUTH_TOKEN: process.env.CLAUDE_CODE_OAUTH_TOKEN ?? null,
          CLAUDE_CODE_DISABLE_ARTIFACT: process.env.CLAUDE_CODE_DISABLE_ARTIFACT ?? null,
          CLAUDE_CODE_DISABLE_ATTACHMENTS: process.env.CLAUDE_CODE_DISABLE_ATTACHMENTS ?? null,
          CLAUDE_CODE_DISABLE_AUTO_MEMORY: process.env.CLAUDE_CODE_DISABLE_AUTO_MEMORY ?? null,
          CLAUDE_CODE_DISABLE_CLAUDE_MDS: process.env.CLAUDE_CODE_DISABLE_CLAUDE_MDS ?? null,
          ENABLE_CLAUDEAI_MCP_SERVERS: process.env.ENABLE_CLAUDEAI_MCP_SERVERS ?? null,
        },
      },
      null,
      2,
    ),
    'utf8',
  )
}

if (process.env.FAKE_AGENT_TREE) {
  const child = startLingeringChild()
  child.once('spawn', () => {
    writeFileSync(
      process.env.FAKE_AGENT_TREE,
      JSON.stringify({ bridge: process.ppid, agent: process.pid, child: child.pid }),
    )
  })
  child.unref()
}

const sessionId = randomUUID()
let initCount = 0
// For each prompt, the exact messages to send. 'wait_for_stop' leaves the turn running.
const scriptedTurns = JSON.parse(process.env.FAKE_AGENT_TURNS ?? '[]')
// Set while a turn waits for an interrupt: the documented reason the loop would end with.
let pendingAbortReason = null

function emit(message) {
  writeJsonLine({ ...message, uuid: randomUUID(), session_id: sessionId })
}

function emitInit() {
  initCount += 1
  const variant = process.env.FAKE_CLAUDE_INIT ?? 'ok'
  if (variant === 'missing' || variant === 'silent') return
  if (variant === 'startup_events') {
    // Documented as the only events that may precede init.
    emit({ type: 'system', subtype: 'hook_started', hook_name: 'SessionStart:startup', hook_event: 'SessionStart' })
  }
  const leaked = variant !== 'later_turn' || initCount > 1
  // EndConversation cannot be removed while another tool remains.
  const tools = ['mcp__deejai__ping_mix', 'EndConversation']
  if (leaked && (variant === 'extra_tool' || variant === 'later_turn')) tools.push('Read')
  const servers = [{ name: 'deejai', status: 'connected' }]
  if (variant === 'extra_server') servers.push({ name: 'claude.ai Drive', status: 'pending' })
  emit({
    type: 'system',
    subtype: 'init',
    claude_code_version: '2.1.353',
    cwd: process.cwd(),
    tools: variant === 'unknown_format' ? { count: 2 } : tools,
    mcp_servers: servers,
    model: 'fake-model',
    permissionMode: 'dontAsk',
    slash_commands: [],
    skills: [],
    plugins: [],
    output_style: 'default',
    apiKeySource: 'none',
    capabilities: ['interrupt_receipt_v1'],
  })
}

function emitText(text) {
  emit({
    type: 'stream_event',
    event: { type: 'content_block_delta', index: 0, delta: { type: 'text_delta', text } },
    parent_tool_use_id: null,
  })
}

function emitAssistant(content, extra = {}) {
  emit({
    type: 'assistant',
    message: { type: 'message', role: 'assistant', content },
    parent_tool_use_id: null,
    ...extra,
  })
}

function emitUser(content) {
  emit({ type: 'user', message: { role: 'user', content }, parent_tool_use_id: null })
}

function emitResult(fields) {
  emit({
    type: 'result',
    duration_ms: 1,
    duration_api_ms: 1,
    num_turns: 1,
    stop_reason: null,
    total_cost_usd: 0,
    usage: {},
    modelUsage: {},
    permission_denials: [],
    ...fields,
  })
}

// API failures (login, quota) end as subtype "success" with is_error true and the error text in result.
function emitApiError(text, error, status) {
  emitAssistant([{ type: 'text', text }], { error })
  emitResult({
    subtype: 'success',
    is_error: true,
    api_error_status: status,
    result: text,
    terminal_reason: 'api_error',
  })
}

async function callTestTool(label) {
  const server = mcpConfig?.mcpServers?.deejai
  if (!server?.url) throw new Error('Missing deejai MCP server config')
  const headers = { 'content-type': 'application/json', ...(server.headers ?? {}) }
  const response = await fetch(server.url, {
    method: 'POST',
    headers,
    body: JSON.stringify({
      jsonrpc: '2.0',
      id: 1,
      method: 'tools/call',
      params: { name: 'ping_mix', arguments: { label } },
    }),
  })
  if (!response.ok) throw new Error(`MCP HTTP ${response.status}`)
  return await response.json()
}

// What 2.1.358 answers to `initialize`, without what is about the account, plus a level and a name that no version has.
const levels = ['low', 'medium', 'high', 'xhigh', 'max']
const MODELS = [
  { value: 'default', resolvedModel: 'claude-opus-5-6', displayName: 'Default (recommended)', supportsEffort: true, supportedEffortLevels: levels },
  { value: 'opus', resolvedModel: 'claude-opus-5-6', displayName: 'Opus 5.6', supportsEffort: true, supportedEffortLevels: [...levels, 'novo'] },
  { value: 'sonnet', resolvedModel: 'claude-sonnet-5-6', displayName: 'Sonnet 5.6', supportsEffort: true, supportedEffortLevels: levels },
  { value: '--settings=x', resolvedModel: 'x', displayName: 'Nome perigoso', supportsEffort: true, supportedEffortLevels: levels },
  { value: 'claude-haiku-4-5-20251001', resolvedModel: 'claude-haiku-4-5-20251001', displayName: 'Haiku 4.5', overflow: true },
]
// 'no_default' refuses to go back to the default, and 'no_effort' refuses any effort. 'silent' and 'error' stand for a program that no longer knows these requests. Anything else is the exact answer.
const modelsMode = process.env.FAKE_CLAUDE_MODELS ?? 'ok'

function answerControl({ request_id, request }) {
  if (modelsMode === 'silent') return
  const answer = response => writeJsonLine({ type: 'control_response', response: { request_id, ...response } })
  // Seen in 2.1.358. The oldest version that the bridge takes gives only the text.
  const code = process.env.FAKE_CLAUDE_REFUSAL
  const refuse = error => answer({ subtype: 'error', error, ...(code && { error_code: code }) })
  if (modelsMode === 'error') return refuse(`Unsupported control request subtype: ${request.subtype}`)
  if (request.subtype === 'initialize') {
    const response = modelsMode === 'ok' ? { commands: [], models: MODELS } : JSON.parse(modelsMode)
    return answer({ subtype: 'success', response })
  }
  if (modelsMode === 'no_effort' && request.settings?.effortLevel) return refuse('No effort')
  if (modelsMode === 'no_default' && request.subtype === 'set_model' && !request.model) return refuse('No default')
  if (request.subtype === 'set_model' && request.model && !MODELS.some(({ value }) => value === request.model)) {
    return refuse(`Model '${request.model}' not found`)
  }
  answer({ subtype: 'success' })
}

const rl = createInterface({ input: process.stdin, crlfDelay: Infinity })
rl.on('close', () => {
  // How the agent reacts when its input ends, which is how the bridge asks it to leave.
  const stayMs = { slow: 200, ignore: 60_000 }[process.env.FAKE_AGENT_EXIT]
  if (stayMs) setTimeout(() => {}, stayMs)
})
rl.on('line', line => {
  const trimmed = line.trim()
  if (!trimmed) return
  const msg = JSON.parse(trimmed)
  if (process.env.FAKE_AGENT_INPUT) appendFileSync(process.env.FAKE_AGENT_INPUT, `${trimmed}\n`)

  if (msg.type === 'control_request' && msg.request?.subtype === 'interrupt') {
    writeJsonLine({
      type: 'control_response',
      response: { subtype: 'success', request_id: msg.request_id, response: { still_queued: [] } },
    })
    if (pendingAbortReason) {
      const terminalReason = pendingAbortReason
      pendingAbortReason = null
      if (terminalReason === 'aborted_tools') {
        // Written by Claude Code itself, for the model to read (seen in 2.1.357).
        emitUser([{
          type: 'tool_result',
          tool_use_id: 'toolu_fake_slow',
          content: "The user doesn't want to proceed with this tool use. The tool use was rejected.",
          is_error: true,
        }])
        emitUser([{ type: 'text', text: '[Request interrupted by user for tool use]' }])
      }
      // An interrupted turn has no "interrupted" subtype: it ends as an error whose terminal_reason
      // is aborted_*, and error results carry `errors` instead of `result`.
      emitResult({
        subtype: 'error_during_execution',
        is_error: true,
        ...(terminalReason === 'omitted' ? {} : { terminal_reason: terminalReason }),
        errors: ['Error: Request was aborted.'],
      })
    }
    return
  }

  if (msg.type === 'control_request') return answerControl(msg)
  if (msg.type !== 'user') return
  emitInit()
  if (process.env.FAKE_CLAUDE_INIT === 'silent') return

  const script = scriptedTurns.shift()
  if (script) {
    for (const step of script) {
      if (step === 'wait_for_stop') pendingAbortReason = 'aborted_streaming'
      else emit(step)
    }
    return
  }

  const mode = process.env.FAKE_AGENT_MODE ?? 'tool'
  const text = String(msg.message?.content ?? '')
  if (mode === 'check' || mode === 'check_unisolated') {
    void (async () => {
      const { label, pieces, waits, tool } = answerCheck(text, mode === 'check_unisolated')
      const id = randomUUID()
      if (label) {
        emitAssistant([{ type: 'tool_use', id, name: 'mcp__deejai__ping_mix', input: { label } }])
        const { content, isError } = (await callTestTool(label)).result
        emitUser([{ type: 'tool_result', tool_use_id: id, content, is_error: isError }])
      }
      if (tool) emitAssistant([{ type: 'tool_use', id, name: tool.claude, input: {} }])
      if (waits) pendingAbortReason = 'aborted_streaming'
      pieces.forEach(emitText)
      if (!waits) emitResult({ subtype: 'success', is_error: false, result: pieces.join(''), terminal_reason: 'completed' })
    })()
    return
  }
  if (mode === 'not_logged_in') {
    emitApiError('Not logged in · Please run /login', 'authentication_failed', null)
    return
  }
  if (mode === 'out_of_credit') {
    emitApiError('Credit balance is too low', 'billing_error', 402)
    return
  }
  if (mode === 'execution_error' || text.includes('[error]')) {
    emitText('Vou conferir o billing e o credit da faixa.')
    emitResult({
      subtype: 'error_during_execution',
      is_error: true,
      errors: ['Error: something broke while running the turn'],
    })
    return
  }
  if (mode === 'slow' || text.includes('[slow]')) {
    pendingAbortReason = 'aborted_streaming'
    emitText('Pensando...')
    return
  }
  if (text.includes('[slow-no-reason]')) {
    // terminal_reason is optional in the documented type.
    pendingAbortReason = 'omitted'
    emitText('Pensando...')
    return
  }
  if (text.includes('[slow-tool]')) {
    pendingAbortReason = 'aborted_tools'
    emitAssistant([{ type: 'tool_use', id: 'toolu_fake_slow', name: 'mcp__deejai__ping_mix', input: {} }])
    return
  }

  void (async () => {
    const toolId = 'toolu_fake_1'
    const label = text.includes('[refused-tool]') ? 'recusada' : 'from-claude'
    emitAssistant([
      { type: 'tool_use', id: toolId, name: 'mcp__deejai__ping_mix', input: { label } },
    ])
    const { content = [], isError } = (await callTestTool(label)).result ?? {}
    // The real one gives the content as it came, but only its text when the tool failed (seen in 2.1.357).
    emitUser([
      isError
        ? { type: 'tool_result', content: content.map(part => part.text).join('\n'), is_error: true, tool_use_id: toolId }
        : { type: 'tool_result', tool_use_id: toolId, content },
    ])
    emitText('Mixagem conferida ')
    emitText('pelo Claude.')
    emitAssistant([{ type: 'text', text: 'Mixagem conferida pelo Claude.' }])
    emitResult({
      subtype: 'success',
      is_error: false,
      result: 'Mixagem conferida pelo Claude.',
      stop_reason: 'end_turn',
      terminal_reason: 'completed',
    })
  })().catch(error => {
    emitResult({
      subtype: 'error_during_execution',
      is_error: true,
      errors: [String(error?.message ?? error)],
    })
  })
})
