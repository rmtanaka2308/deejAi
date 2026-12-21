import { readFileSync, writeFileSync } from 'node:fs'
import { createInterface } from 'node:readline'

const args = process.argv.slice(2)

function writeJsonLine(payload) {
  process.stdout.write(`${JSON.stringify(payload)}\n`)
}

if (args.includes('--version') || args.includes('-v')) {
  process.stdout.write('2.1.353 (Fake Claude Code)\n')
  process.exit(0)
}

if (args[0] === 'auth' && args[1] === 'status') {
  const loggedOut = process.env.FAKE_AGENT_AUTH === 'logged_out'
  writeJsonLine(
    loggedOut
      ? { loggedIn: false, authMethod: 'none' }
      : { loggedIn: true, authMethod: 'claude.ai' },
  )
  process.exit(loggedOut ? 1 : 0)
}

const mcpConfigIndex = args.indexOf('--mcp-config')
let mcpConfig = null
if (mcpConfigIndex >= 0 && args[mcpConfigIndex + 1]) {
  const value = args[mcpConfigIndex + 1]
  mcpConfig = value.trim().startsWith('{')
    ? JSON.parse(value)
    : JSON.parse(readFileSync(value, 'utf8'))
}

if (process.env.FAKE_AGENT_REPORT) {
  writeFileSync(
    process.env.FAKE_AGENT_REPORT,
    JSON.stringify(
      {
        argv: args,
        cwd: process.cwd(),
        mcpConfig,
        envSnapshot: {
          CLAUDECODE: process.env.CLAUDECODE ?? null,
          CLAUDE_CODE_ENTRYPOINT: process.env.CLAUDE_CODE_ENTRYPOINT ?? null,
          CLAUDE_CODE_SESSION_ID: process.env.CLAUDE_CODE_SESSION_ID ?? null,
          CLAUDE_CONFIG_DIR: process.env.CLAUDE_CONFIG_DIR ?? null,
          CLAUDE_CODE_OAUTH_TOKEN: process.env.CLAUDE_CODE_OAUTH_TOKEN ?? null,
        },
      },
      null,
      2,
    ),
    'utf8',
  )
}

let slowPending = false

async function callTestTool() {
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
      params: { name: 'ping_mix', arguments: { label: 'from-claude' } },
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

  if (
    msg.type === 'interrupt' ||
    (msg.type === 'control_request' && msg.request?.subtype === 'interrupt')
  ) {
    if (msg.request_id) {
      writeJsonLine({
        type: 'control_response',
        response: { subtype: 'success', request_id: msg.request_id },
      })
    }
    if (slowPending) {
      slowPending = false
      writeJsonLine({
        type: 'result',
        subtype: 'interrupted',
        is_error: false,
        result: 'Interrompido a pedido.',
      })
    }
    return
  }

  if (msg.type !== 'user') return

  const mode = process.env.FAKE_AGENT_MODE ?? 'tool'
  const text = String(msg.message?.content ?? '')
  if (mode === 'not_logged_in') {
    writeJsonLine({
      type: 'result',
      subtype: 'error',
      is_error: true,
      result: 'Not logged in. Please run `claude auth login`.',
    })
    return
  }
  if (mode === 'out_of_credit') {
    writeJsonLine({
      type: 'result',
      subtype: 'error',
      is_error: true,
      result: 'Credit balance is too low to continue.',
    })
    return
  }
  if (mode === 'slow' || text.includes('[slow]')) {
    slowPending = true
    writeJsonLine({
      type: 'stream_event',
      event: { type: 'content_block_delta', delta: { type: 'text_delta', text: 'Pensando...' } },
    })
    return
  }

  void (async () => {
    const toolId = 'toolu_fake_1'
    writeJsonLine({
      type: 'assistant',
      message: {
        role: 'assistant',
        content: [{ type: 'tool_use', id: toolId, name: 'mcp__deejai__ping_mix', input: { label: 'from-claude' } }],
      },
    })
    const toolReply = await callTestTool()
    const toolText = toolReply.result?.content?.[0]?.text ?? '{}'
    writeJsonLine({
      type: 'user',
      message: {
        role: 'user',
        content: [{ type: 'tool_result', tool_use_id: toolId, content: toolText }],
      },
    })
    writeJsonLine({
      type: 'stream_event',
      event: { type: 'content_block_delta', delta: { type: 'text_delta', text: 'Mixagem conferida ' } },
    })
    writeJsonLine({
      type: 'stream_event',
      event: { type: 'content_block_delta', delta: { type: 'text_delta', text: 'pelo Claude.' } },
    })
    writeJsonLine({
      type: 'result',
      subtype: 'success',
      is_error: false,
      result: 'Mixagem conferida pelo Claude.',
    })
  })().catch(error => {
    writeJsonLine({
      type: 'result',
      subtype: 'error',
      is_error: true,
      result: String(error?.message ?? error),
    })
  })
})
