import assert from 'node:assert/strict'
import { randomUUID } from 'node:crypto'
import { test } from 'node:test'
import { AgentFailure } from '../errors.ts'
import { buildChildEnv, checkAgentStatus, isAgentReleased, listAgentModels, startAgentSession } from '../index.ts'
import type { BridgeEvent } from '../types.ts'
import { startFakeMcpServer, type FakeMcpServer } from './fakeMcpServer.ts'

function deferred() {
  let resolve!: () => void
  const promise = new Promise<void>(finish => { resolve = finish })
  return { promise, resolve }
}

const free = 'openrouter/free'
const selected = 'example/dj:free'
const env = { OPENROUTER_API_KEY: randomUUID() }
const reply = (message: object) => Response.json({ choices: [{ message, finish_reason: 'tool_calls' in message ? 'tool_calls' : 'stop' }] })
const call = (name: string) => reply({ tool_calls: [
  { type: 'function', id: 'one', function: { name, arguments: JSON.stringify({ label: 'sala' }) } },
] })

async function withRouter(mock: (path: string, init: RequestInit) => Response | Promise<Response>, run: () => Promise<void>) {
  const original = globalThis.fetch
  globalThis.fetch = async (url, init = {}) => {
    const target = new URL(String(url))
    if (target.hostname === '127.0.0.1') return original(url, init)
    assert.equal(target.origin, 'https://openrouter.ai')
    assert.equal(init.redirect, 'error')
    assert.ok(new Headers(init.headers).get('authorization') === 'Bearer ' + env.OPENROUTER_API_KEY)
    return mock(target.pathname, init)
  }
  try { await run() } finally { globalThis.fetch = original }
}

test('OpenRouter never passes its key to local agents or makes requests without a key', async () => {
  assert.equal(isAgentReleased('openrouter'), true)
  assert.deepEqual(buildChildEnv({}, env), {})
  assert.deepEqual(buildChildEnv(env, {}), {})
  let requests = 0
  await withRouter(() => { requests++; return Response.json({}) }, async () => {
    const missing = await checkAgentStatus('openrouter', { env: { OPENROUTER_API_KEY: '' } })
    assert.equal(missing.error?.code, 'not_logged_in')
    assert.equal(requests, 0)
  })
})

test('OpenRouter validates login and offers only free models supporting tools', async () => {
  const model = { id: selected, name: 'DJ', supported_parameters: ['tools'], pricing: { prompt: '0', completion: '0' } }
  await withRouter(path => {
    if (path === '/api/v1/key') return Response.json({ data: {} })
    assert.equal(path, '/api/v1/models')
    return Response.json({ data: [model, model, { ...model, id: 'example/paid' },
      { ...model, id: 'example/text:free', supported_parameters: [] },
      { ...model, id: 'example/cost:free', pricing: { ...model.pricing, request: '0.01' } }] })
  }, async () => {
    assert.equal((await checkAgentStatus('openrouter', { env })).loggedIn, true)
    const models = await listAgentModels('openrouter', { env })
    assert.deepEqual(models.map(m => m.id), [free, selected])
    assert.equal(models[0].isDefault, true)
  })
})

async function conversation(answer: (body: Record<string, unknown>, signal: AbortSignal) => Response | Promise<Response>,
  run: (session: Awaited<ReturnType<typeof startAgentSession>>, events: BridgeEvent[], done: Promise<void>, mcp: FakeMcpServer) => Promise<void>) {
  const mcp = await startFakeMcpServer()
  const events: BridgeEvent[] = []
  const end = deferred()
  try {
    await withRouter((path, init) => {
      assert.equal(path, '/api/v1/chat/completions')
      assert.ok(!String(init.body).includes(mcp.token))
      return answer(JSON.parse(String(init.body)), init.signal!)
    }, async () => {
      const session = await startAgentSession({ agent: 'openrouter', mcp, env, onEvent(event) {
        events.push(event)
        if (event.type === 'error' || event.type === 'turn_completed') end.resolve()
      } })
      try {
        await run(session, events, end.promise, mcp)
        assert.ok(!JSON.stringify([session.launchSpec, events]).includes(env.OPENROUTER_API_KEY))
      } finally { await session.stop() }
    })
    return mcp.calls
  } finally { await mcp.close() }
}

test('OpenRouter refuses paid models and unsupported effort before sending a prompt', { timeout: 5000 }, async () => {
  let sent = false
  await conversation(() => { sent = true; return reply({ content: 'ok' }) }, async session => {
    for (const choice of [{ model: 'example/paid' }, { model: 'example/dj:online:free' }, { effort: 'high' as const }]) {
      await assert.rejects(session.sendPrompt('oi', choice), e => e instanceof AgentFailure && e.agentError.code === 'model_refused')
    }
  })
  assert.equal(sent, false)
})

test('the next prompt sees the completed exchange but no stale tool data', { timeout: 5000 }, async () => {
  const requests: unknown[] = []
  const second = deferred()
  await conversation(body => {
    requests.push(body.messages)
    if (requests.length === 1) return call('ping_mix')
    if (requests.length === 2) return reply({ content: 'Feito.' })
    second.resolve()
    return reply({ content: 'Sim.' })
  }, async (session, events, done) => {
    await session.sendPrompt('Ajuste')
    await done
    assert.equal(events.at(-1)?.type, 'turn_completed')
    await session.sendPrompt('Deu certo?')
    await second.promise
    assert.deepEqual((requests[2] as object[]).slice(1), [
      { role: 'user', content: 'Ajuste' }, { role: 'assistant', content: 'Feito.' },
      { role: 'user', content: 'Deu certo?' },
    ])
  })
})

test('OpenRouter falls back to free routing and executes the local DJ tool only once', { timeout: 5000 }, async () => {
  const models: unknown[] = []
  const calls = await conversation(body => {
    models.push(body.model)
    assert.deepEqual(body.provider, { require_parameters: true, max_price: { prompt: '0', completion: '0', request: '0' } })
    assert.match(JSON.stringify(body.tools), /ping_mix/)
    if (models.length === 1) return new Response(null, { status: 503 })
    if (models.length === 2) return call('ping_mix')
    assert.match(JSON.stringify(body.messages), /applied/)
    return reply({ content: 'Pronto.' })
  }, async (session, events, done) => {
    await session.sendPrompt('Ajuste a mixagem', { model: selected })
    await done
    assert.deepEqual(events.at(-1), { type: 'turn_completed', text: 'Pronto.' })
  })
  assert.deepEqual(models, [selected, free, free])
  assert.deepEqual(calls, [{ name: 'ping_mix', arguments: { label: 'sala' } }])
})

test('OpenRouter rejects unknown tools and never relays raw provider errors', { timeout: 5000 }, async () => {
  for (const response of [call('other'), new Response(env.OPENROUTER_API_KEY, { status: 401 })]) {
    const calls = await conversation(() => response, async (session, events, done) => {
      await session.sendPrompt('oi')
      await done
      assert.equal(events.at(-1)?.type, 'error')
    })
    assert.deepEqual(calls, [])
  }
})

test('OpenRouter interruption ends a pending request once', { timeout: 5000 }, async () => {
  const started = deferred()
  await conversation((_, signal) => new Promise((_, reject) => {
    signal.addEventListener('abort', () => reject(signal.reason))
    started.resolve()
  }), async (session, events, done) => {
    await session.sendPrompt('oi')
    await started.promise
    await session.interrupt()
    await done
    assert.deepEqual(events.filter(e => e.type === 'turn_completed'), [{ type: 'turn_completed', text: '', interrupted: true }])
  })
})

test('free routing keeps a completed edit when the next inference fails', { timeout: 5000 }, async () => {
  let count = 0
  const calls = await conversation(body => {
    if (++count === 1) return call('ping_mix')
    if (count === 2) return new Response(null, { status: 503 })
    assert.equal(body.model, free)
    assert.match(JSON.stringify(body.messages), /applied/)
    return reply({ content: 'Feito.' })
  }, async (session, events, done) => {
    await session.sendPrompt('oi', { model: selected })
    await done
    assert.equal(events.at(-1)?.type, 'turn_completed')
  })
  assert.equal(calls.length, 1)
})

test('the free quota and endless tool rounds both stop without a paid request', { timeout: 5000 }, async () => {
  for (const quota of [true, false]) {
    let count = 0
    await conversation(body => {
      assert.equal(body.model, free)
      count++
      if (quota) return new Response(null, { status: 429 })
      return reply({ tool_calls: [{ id: String(count), type: 'function', function: { name: 'ping_mix', arguments: '{}' } }] })
    }, async (session, events, done) => {
      await session.sendPrompt('oi')
      await done
      const last = events.at(-1)
      assert.ok(last?.type === 'error')
      assert.equal(last.error.code, quota ? 'usage_limit_reached' : 'agent_error')
      assert.equal(count, quota ? 1 : 16)
    })
  }
})

test('OpenRouter cancels a pending MCP tool too', { timeout: 5000 }, async () => {
  await conversation(() => reply({ tool_calls: [{ id: 'slow', type: 'function',
    function: { name: 'ping_mix', arguments: JSON.stringify({ label: 'lento' }) } }] }),
  async (session, events, done, mcp) => {
    try {
      await session.sendPrompt('oi')
      for (let i = 0; i < 100 && !mcp.calls.length; i++) await new Promise(resolve => setTimeout(resolve, 10))
      await session.interrupt()
      await done
      for (let i = 0; i < 100 && !mcp.cancelledRequests.length; i++) await new Promise(resolve => setTimeout(resolve, 10))
      assert.equal(mcp.cancelledRequests.length, 1)
      assert.deepEqual(events.at(-1), { type: 'turn_completed', text: '', interrupted: true })
    } finally { mcp.releaseSlowCalls() }
  })
})
