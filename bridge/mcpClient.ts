import type { ValidatedMcpTarget } from './isolation.ts'

export type McpTool = {
  name: string
  description?: string
  inputSchema: Record<string, unknown>
}

export type McpToolResult = {
  content: Array<Record<string, unknown>>
  isError: boolean
}

const PROTOCOL_VERSION = '2025-03-26'

// The few calls the bridge makes to the app's own MCP server, over Streamable HTTP:
// https://modelcontextprotocol.io/specification/2025-03-26/basic/transports
// It only reads plain JSON replies, because the server at the other end is ours.
export function createMcpClient(target: ValidatedMcpTarget) {
  let nextId = 1
  let sessionId: string | null = null

  async function post(payload: Record<string, unknown>, signal?: AbortSignal): Promise<Response> {
    const response = await fetch(target.url, {
      method: 'POST',
      // The token must never follow a redirect out of the loopback address.
      redirect: 'error',
      headers: {
        'content-type': 'application/json',
        accept: 'application/json, text/event-stream',
        authorization: `Bearer ${target.token}`,
        ...(sessionId ? { 'mcp-session-id': sessionId } : {}),
      },
      body: JSON.stringify({ jsonrpc: '2.0', ...payload }),
      signal,
    })
    if (!response.ok) throw new Error(`deejAi MCP server answered HTTP ${response.status}`)
    return response
  }

  async function request(
    method: string,
    params: Record<string, unknown>,
    signal?: AbortSignal,
  ): Promise<Record<string, unknown>> {
    const id = nextId++
    // Closing the connection does not cancel the work in MCP; this notification does.
    const cancel = () => {
      post({ method: 'notifications/cancelled', params: { requestId: id } }).catch(() => {})
    }
    signal?.addEventListener('abort', cancel, { once: true })
    try {
      const response = await post({ id, method, params }, signal)
      if (method === 'initialize') sessionId = response.headers.get('mcp-session-id')
      const reply = (await response.json()) as {
        result?: Record<string, unknown>
        error?: { message?: string }
      }
      if (reply.error) throw new Error(reply.error.message ?? 'MCP error')
      return reply.result ?? {}
    } finally {
      signal?.removeEventListener('abort', cancel)
    }
  }

  return {
    async listTools(): Promise<McpTool[]> {
      await request('initialize', {
        protocolVersion: PROTOCOL_VERSION,
        capabilities: {},
        clientInfo: { name: 'deejai-bridge', version: '0.1.0' },
      })
      await post({ method: 'notifications/initialized' })
      const tools: McpTool[] = []
      let cursor: unknown
      do {
        const page = await request('tools/list', cursor ? { cursor } : {})
        tools.push(...((page.tools ?? []) as McpTool[]))
        cursor = page.nextCursor
      } while (cursor)
      return tools
    },

    async callTool(name: string, args: unknown, signal: AbortSignal): Promise<McpToolResult> {
      const result = await request('tools/call', { name, arguments: args ?? {} }, signal)
      return {
        content: Array.isArray(result.content) ? result.content : [],
        isError: result.isError === true,
      }
    },
  }
}
