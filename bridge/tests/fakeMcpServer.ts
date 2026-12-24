import { randomBytes } from 'node:crypto'
import { createServer, type IncomingMessage, type ServerResponse } from 'node:http'

export type RecordedToolCall = {
  name: string
  arguments: Record<string, unknown>
}

export type FakeMcpServer = {
  readonly url: string
  readonly token: string
  readonly calls: RecordedToolCall[]
  readonly unauthorizedAttempts: number
  readonly cancelledRequests: unknown[]
  releaseSlowCalls(): void
  close(): Promise<void>
}

function readBody(req: IncomingMessage): Promise<string> {
  return new Promise((resolve, reject) => {
    const chunks: Uint8Array[] = []
    req.on('data', (chunk: Uint8Array) => chunks.push(chunk))
    req.on('end', () => resolve(Buffer.concat(chunks).toString('utf8')))
    req.on('error', reject)
  })
}

function sendJson(res: ServerResponse, status: number, payload: unknown) {
  res.writeHead(status, { 'content-type': 'application/json' })
  res.end(JSON.stringify(payload))
}

export async function startFakeMcpServer(
  onCommand?: (label: string) => void,
): Promise<FakeMcpServer> {
  const token = randomBytes(16).toString('hex')
  const calls: RecordedToolCall[] = []
  const slowCalls: Array<{ id: unknown; finish(): void }> = []
  const cancelledRequests: unknown[] = []
  let unauthorizedAttempts = 0

  const server = createServer((req, res) => {
    void (async () => {
      if (req.headers.authorization !== `Bearer ${token}`) {
        unauthorizedAttempts += 1
        sendJson(res, 401, { error: 'Unauthorized' })
        return
      }
      if (req.method !== 'POST' || req.url !== '/mcp') {
        sendJson(res, 404, { error: 'Not found' })
        return
      }
      const rpc = JSON.parse(await readBody(req)) as {
        id?: string | number
        method?: string
        params?: Record<string, unknown>
      }
      if (rpc.method === 'initialize') {
        sendJson(res, 200, {
          jsonrpc: '2.0',
          id: rpc.id,
          result: {
            protocolVersion: '2025-03-26',
            capabilities: { tools: {} },
            serverInfo: { name: 'deejai-test-mcp', version: '0.1.0' },
          },
        })
        return
      }
      if (rpc.method?.startsWith('notifications/')) {
        if (rpc.method === 'notifications/cancelled') {
          // Recorded only when it names a call that is really running.
          const { requestId } = rpc.params ?? {}
          if (slowCalls.some(call => call.id === requestId)) cancelledRequests.push(requestId)
        }
        res.writeHead(202)
        res.end()
        return
      }
      if (rpc.method === 'tools/list') {
        sendJson(res, 200, {
          jsonrpc: '2.0',
          id: rpc.id,
          result: {
            tools: [
              {
                name: 'ping_mix',
                description: 'Ferramenta de teste da mixagem.',
                inputSchema: {
                  type: 'object',
                  properties: { label: { type: 'string' } },
                  required: ['label'],
                },
              },
            ],
          },
        })
        return
      }
      if (rpc.method === 'tools/call') {
        const name = String(rpc.params?.name ?? '')
        const args = (rpc.params?.arguments ?? {}) as Record<string, unknown>
        calls.push({ name, arguments: args })
        if (name === 'ping_mix') {
          const label = String(args.label ?? '')
          // MCP reports a tool failure in the result, and a protocol failure as an RPC error.
          if (label === 'falha') {
            const content = [{ type: 'text', text: 'faixa não encontrada' }]
            sendJson(res, 200, { jsonrpc: '2.0', id: rpc.id, result: { content, isError: true } })
            return
          }
          if (label === 'recusada') {
            const content = [{ type: 'text', text: 'A pessoa recusou esta mudança.' }]
            sendJson(res, 200, { jsonrpc: '2.0', id: rpc.id, result: { content, isError: true } })
            return
          }
          if (label === 'erro') {
            const error = { code: -32603, message: 'faixa não encontrada' }
            sendJson(res, 200, { jsonrpc: '2.0', id: rpc.id, error })
            return
          }
          if (label === 'lento') {
            await new Promise<void>(finish => slowCalls.push({ id: rpc.id, finish }))
          }
          onCommand?.(label)
          sendJson(res, 200, {
            jsonrpc: '2.0',
            id: rpc.id,
            result: {
              content: [{ type: 'text', text: JSON.stringify({ ok: true, applied: label }) }],
            },
          })
          return
        }
      }
      sendJson(res, 200, {
        jsonrpc: '2.0',
        id: rpc.id,
        error: { code: -32601, message: `Method not found: ${String(rpc.method)}` },
      })
    })()
  })

  await new Promise<void>(resolve => {
    server.listen(0, '127.0.0.1', () => resolve())
  })
  const address = server.address()
  if (!address || typeof address === 'string') {
    throw new Error('Failed to bind fake MCP server')
  }

  return {
    url: `http://127.0.0.1:${address.port}/mcp`,
    token,
    calls,
    get unauthorizedAttempts() {
      return unauthorizedAttempts
    },
    cancelledRequests,
    releaseSlowCalls: () => slowCalls.splice(0).forEach(call => call.finish()),
    close: () => new Promise<void>(resolve => server.close(() => resolve())),
  }
}
