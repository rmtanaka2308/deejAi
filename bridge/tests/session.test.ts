import assert from 'node:assert/strict'
import { spawn } from 'node:child_process'
import { dirname, resolve } from 'node:path'
import { createInterface } from 'node:readline'
import { test } from 'node:test'
import { fileURLToPath } from 'node:url'
import { startFakeMcpServer } from './fakeMcpServer.ts'

const here = dirname(fileURLToPath(import.meta.url))

type Line = {
  id?: string
  ok?: boolean
  session?: string
  event?: { type: string }
}

test('Cada evento diz de qual conversa veio, pelo id do pedido que a abriu', async () => {
  const mcp = await startFakeMcpServer()
  const child = spawn(process.execPath, [resolve(here, '../process.ts')], {
    stdio: ['pipe', 'pipe', 'ignore'],
    windowsHide: true,
  })
  const lines: Line[] = []
  let wake = () => {}
  createInterface({ input: child.stdout!, crlfDelay: Infinity }).on('line', line => {
    lines.push(JSON.parse(line) as Line)
    wake()
  })
  const waitFor = async (matches: (line: Line) => boolean) => {
    const limit = setTimeout(() => {
      child.kill('SIGKILL')
      wake()
    }, 8000)
    while (!lines.some(matches)) {
      assert.equal(child.killed, false, `a ponte não disse o esperado: ${JSON.stringify(lines)}`)
      await new Promise<void>(resume => (wake = resume))
    }
    clearTimeout(limit)
  }
  const request = async (payload: { id: string; [field: string]: unknown }) => {
    child.stdin!.write(`${JSON.stringify(payload)}\n`)
    await waitFor(line => line.id === payload.id)
    assert.equal(lines.find(line => line.id === payload.id)?.ok, true)
  }
  const start = (id: string) =>
    request({
      id,
      op: 'start',
      agent: 'claude',
      mcp: { url: mcp.url, token: mcp.token },
      options: { command: process.execPath, commandArgsPrefix: [resolve(here, 'fakeClaude.mjs')] },
    })
  const turnsCompleted = () => lines.filter(line => line.event?.type === 'turn_completed').length

  try {
    await start('conversa-1')
    await request({ id: 'pedido-1', op: 'prompt', text: 'oi' })
    await waitFor(() => turnsCompleted() === 1)
    // Ends the first one, which only then says that it stopped.
    await start('conversa-2')
    await request({ id: 'pedido-2', op: 'prompt', text: 'oi' })
    await waitFor(() => turnsCompleted() === 2)

    const types = (session: string | undefined) =>
      lines.filter(line => line.event && line.session === session).map(line => line.event!.type)
    const turn = ['tool_call', 'tool_result', 'text_delta', 'text_delta', 'turn_completed']
    assert.deepEqual(types(undefined), [], 'há eventos sem a conversa')
    assert.deepEqual(types('conversa-1'), [...turn, 'stopped'])
    assert.deepEqual(types('conversa-2'), turn)
  } finally {
    child.kill('SIGKILL')
    await mcp.close()
  }
})
