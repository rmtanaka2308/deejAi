// Why the AI could not answer, taken from the fields each program documents.
// Claude Code: https://code.claude.com/docs/en/agent-sdk/typescript#sdkassistantmessage,
//   #sdkresultmessage and #sdkratelimitevent, and https://code.claude.com/docs/en/headless#handle-api-retries
// Codex: codex-rs/app-server-protocol/schema/typescript/v2 at rust-v0.180.0, in openai/codex
import assert from 'node:assert/strict'
import { spawn } from 'node:child_process'
import { dirname, resolve } from 'node:path'
import { createInterface } from 'node:readline'
import { test } from 'node:test'
import { fileURLToPath } from 'node:url'
import {
  checkAgentStatus,
  startAgentSession,
  type AgentErrorCode,
  type AgentKind,
  type BridgeEvent,
} from '../index.ts'
import './checkRealAgents.test.ts'
import './program.test.ts'
import { startFakeMcpServer } from './fakeMcpServer.ts'

const here = dirname(fileURLToPath(import.meta.url))

// The agent's own text never reaches the app, and it points to the wrong cause on purpose.
const PRIVATE = ['pessoa@example.com', 'org_9f2c', 'sk-fake-123', 'C:\\Users\\pessoa']
const RAW_TEXT = `Billing, credit, usage limit and login for ${PRIVATE.join(' ')}`

const RESET_SECONDS = 4_102_444_800
const RESET_ISO = '2100-01-01T00:00:00.000Z'
const LATER_SECONDS = RESET_SECONDS + 86_400
const LATER_ISO = '2100-01-02T00:00:00.000Z'

type Step = string | Record<string, unknown>
type ErrorEvent = Extract<BridgeEvent, { type: 'error' }>

const isTurnEnd = (e: BridgeEvent) => e.type === 'turn_completed' || e.type === 'error'
const errorsIn = (events: BridgeEvent[]) => events.filter((e): e is ErrorEvent => e.type === 'error')

function fakeOptions(agent: AgentKind, env: Record<string, string>) {
  return {
    command: process.execPath,
    commandArgsPrefix: [resolve(here, agent === 'claude' ? 'fakeClaude.mjs' : 'fakeCodex.mjs')],
    env,
    allowUnverifiedCodex: agent === 'codex',
  }
}

async function open(agent: AgentKind, turns: Step[][]) {
  const mcp = await startFakeMcpServer()
  const events: BridgeEvent[] = []
  const session = await startAgentSession({
    agent,
    mcp: { url: mcp.url, token: mcp.token },
    onEvent: e => events.push(e),
    ...fakeOptions(agent, { FAKE_AGENT_TURNS: JSON.stringify(turns) }),
  })
  return {
    session,
    events,
    // The limit only ends a test that already failed.
    async until(condition: () => boolean, what: string) {
      const deadline = Date.now() + 4000
      while (!condition()) {
        if (Date.now() > deadline) throw new Error(`Timed out waiting for ${what}. Received: ${JSON.stringify(events)}`)
        await new Promise(done => setTimeout(done, 5))
      }
    },
    async close() {
      await session.stop()
      await mcp.close()
    },
  }
}

// Sends one prompt for each scripted turn and returns the events of each.
async function converse(agent: AgentKind, turns: Step[][]): Promise<BridgeEvent[][]> {
  const run = await open(agent, turns)
  const starts: number[] = []
  try {
    for (const turn of turns) {
      const start = run.events.length
      starts.push(start)
      await run.session.sendPrompt('oi')
      if (turn.includes('wait_for_stop')) {
        await run.until(() => run.events.slice(start).some(e => e.type === 'retrying'), 'a retry notice')
        await run.session.interrupt()
      }
      await run.until(() => run.events.slice(start).some(isTurnEnd), 'the end of the turn')
    }
  } finally {
    await run.close()
  }
  const everything = JSON.stringify(run.events)
  for (const secret of PRIVATE) assert.ok(!everything.includes(JSON.stringify(secret).slice(1, -1)), everything)
  return starts.map((start, i) => run.events.slice(start, starts[i + 1]).filter(e => e.type !== 'stopped'))
}

// What the app learns from a failure: one error, with the cause and when the limit comes back.
function failure(events: BridgeEvent[]) {
  const errors = errorsIn(events)
  assert.equal(errors.length, 1, JSON.stringify(events))
  assert.equal(events.some(e => e.type === 'turn_completed'), false, JSON.stringify(events))
  const { code, message, hint, ...rest } = errors[0].error
  for (const text of [message, hint]) {
    assert.ok(text.length > 0 && text.length <= 170, text)
    assert.doesNotMatch(text, /\b(API|HTTP|JSON|MCP|token|status|undefined|null)\b|\d{3}/i)
  }
  return { code, ...rest }
}

async function assertCauses(agent: AgentKind, cases: Array<[string, Step[], AgentErrorCode]>) {
  const turns = await converse(agent, cases.map(([, steps]) => steps))
  assert.deepEqual(
    cases.map(([name], i) => [name, failure(turns[i])]),
    cases.map(([name, , code]) => [name, { code }]),
  )
}

// ---------------------------------------------------------------- Claude Code

function claudeLimit(info: Record<string, unknown>): Step {
  return { type: 'rate_limit_event', rate_limit_info: info }
}

function claudeRetry(error: string, status: number | null, extra: object = {}): Step {
  return {
    type: 'system',
    subtype: 'api_retry',
    attempt: 1,
    max_retries: 10,
    retry_delay_ms: 500,
    error_status: status,
    error,
    ...extra,
  }
}

// A failed request ends as subtype "success" with is_error true.
function claudeFailure(error: string | undefined, status: number | null, text = RAW_TEXT, reason = 'api_error'): Step[] {
  return [
    { type: 'assistant', message: { role: 'assistant', content: [{ type: 'text', text }] }, parent_tool_use_id: null, error },
    { type: 'result', subtype: 'success', is_error: true, api_error_status: status, result: text, terminal_reason: reason },
  ]
}

const CLAUDE_ANSWER: Step = {
  type: 'result',
  subtype: 'success',
  is_error: false,
  result: 'Pronto.',
  terminal_reason: 'completed',
}

test('claude: cada causa vem do campo proprio, e nao do texto', async () => {
  await assertCauses('claude', [
    ['login', claudeFailure('authentication_failed', 401), 'not_logged_in'],
    ['login que nem chegou ao servico', claudeFailure('authentication_failed', null), 'not_logged_in'],
    // Signing in again does not clear it: https://code.claude.com/docs/en/errors#your-account-is-on-hold
    ['conta suspensa', claudeFailure('account_on_hold', 403), 'account_blocked'],
    ['conta sem permissao', claudeFailure('oauth_org_not_allowed', 403), 'account_blocked'],
    ['sem credito', claudeFailure('billing_error', 402), 'out_of_credit'],
    // A 529 that ends the turn arrives as server_error.
    ['sobrecarregado', claudeFailure('server_error', 529), 'service_unavailable'],
    ['fora do ar', claudeFailure('server_error', 500), 'service_unavailable'],
    ['muitos pedidos, sem relacao com o plano', claudeFailure('rate_limit', 429), 'service_unavailable'],
    ['so o status diz a causa', claudeFailure(undefined, 503), 'service_unavailable'],
    // A null status means that no attempt got a reply.
    ['sem internet', [claudeRetry('unknown', null), ...claudeFailure('server_error', null)], 'no_connection'],
    ['conversa longa demais', claudeFailure('invalid_request', 400, RAW_TEXT, 'prompt_too_long'), 'conversation_too_long'],
    ['pedido invalido', claudeFailure('invalid_request', 400), 'agent_error'],
    ['valor que ainda nao existe', claudeFailure('something_new', null), 'agent_error'],
  ])
})

test('claude: limite do plano diz quando volta, e so quando o programa informa', async () => {
  const blocked = claudeFailure('rate_limit', 429)
  const [withTime, again, afterReset] = await converse('claude', [
    [claudeLimit({ status: 'rejected', resetsAt: RESET_SECONDS, rateLimitType: 'five_hour' }), ...blocked],
    // The event is sent when the limit changes, so a second refusal may come without it.
    blocked,
    [claudeLimit({ status: 'allowed', resetsAt: LATER_SECONDS, rateLimitType: 'five_hour' }), ...claudeFailure('server_error', 500)],
  ])
  assert.deepEqual(failure(withTime), { code: 'usage_limit_reached', resetsAt: RESET_ISO })
  assert.deepEqual(failure(again), { code: 'usage_limit_reached', resetsAt: RESET_ISO })
  assert.deepEqual(failure(afterReset), { code: 'service_unavailable' })

  for (const [name, turn] of [
    ['sem hora', [claudeLimit({ status: 'rejected' }), ...blocked]],
    ['hora que ja passou', [claudeLimit({ status: 'rejected', resetsAt: 1 }), ...blocked]],
    ['hora ilegivel', [claudeLimit({ status: 'rejected', resetsAt: 'amanha' }), ...blocked]],
    // Without the event, the documented message is the last resort, and its time has no date or zone.
    ['so o texto', claudeFailure('rate_limit', 429, "You've hit your session limit · resets 3:45pm")],
  ] as Array<[string, Step[]]>) {
    const [events] = await converse('claude', [turn])
    assert.deepEqual(failure(events), { code: 'usage_limit_reached' }, name)
  }
})

test('claude: limite que ja voltou nao explica uma recusa nova', async () => {
  const blocked = claudeFailure('rate_limit', 429)
  const run = await open('claude', [
    [claudeLimit({ status: 'rejected', resetsAt: RESET_SECONDS, rateLimitType: 'five_hour' }), ...blocked],
    blocked,
  ])
  const realNow = Date.now
  try {
    await run.session.sendPrompt('oi')
    await run.until(() => errorsIn(run.events).length === 1, 'the first refusal')
    // Moves the clock to right after the reset, and lets it run from there.
    const jump = RESET_SECONDS * 1000 + 1 - realNow()
    Date.now = () => realNow() + jump
    await run.session.sendPrompt('oi')
    await run.until(() => errorsIn(run.events).length === 2, 'the second refusal')
    assert.deepEqual(errorsIn(run.events).map(e => e.error.code), ['usage_limit_reached', 'service_unavailable'])
  } finally {
    Date.now = realNow
    await run.close()
  }
})

test('claude: conversa que o programa resume sozinho segue sem erro', async () => {
  const [tooLong] = claudeFailure('invalid_request', 400)
  const [events] = await converse('claude', [[tooLong, { type: 'system', subtype: 'compact_boundary' }, CLAUDE_ANSWER]])
  assert.deepEqual(events.map(e => e.type), ['turn_completed'])
})

test('claude: plano que so continua com credito pede credito, sem prometer hora', async () => {
  const [events] = await converse('claude', [
    [
      claudeLimit({ status: 'rejected', resetsAt: RESET_SECONDS, errorCode: 'credits_required' }),
      ...claudeFailure('rate_limit', 429),
    ],
  ])
  assert.deepEqual(failure(events), { code: 'out_of_credit' })
})

test('claude: aviso de limite perto do fim aparece uma vez e nao interrompe a resposta', async () => {
  const warning = (utilization: number) =>
    claudeLimit({ status: 'allowed_warning', resetsAt: RESET_SECONDS, rateLimitType: 'five_hour', utilization })
  const [first, second] = await converse('claude', [
    [warning(0.9), warning(0.91), CLAUDE_ANSWER],
    [warning(0.92), CLAUDE_ANSWER],
  ])
  assert.deepEqual(first.map(e => e.type), ['usage_warning', 'turn_completed'])
  assert.ok(first[0].type === 'usage_warning' && first[0].message.length > 0)
  assert.equal(first[0].resetsAt, RESET_ISO)
  assert.deepEqual(second.map(e => e.type), ['turn_completed'])
})

test('claude: limite recusado que o credito da conta cobre nao vira erro', async () => {
  // The plan's window is over, but the request goes on with usage credits.
  const [events] = await converse('claude', [
    [claudeLimit({ status: 'rejected', resetsAt: RESET_SECONDS, isUsingOverage: true }), CLAUDE_ANSWER],
  ])
  assert.deepEqual(events.map(e => e.type), ['turn_completed'])
})

test('claude: tentativa que o programa vai repetir nao e falha, e diz a causa', async () => {
  const [events] = await converse('claude', [
    [
      claudeRetry('overloaded', 529),
      claudeRetry('unknown', null),
      claudeRetry('rate_limit', 429, { usage_limit: { resets_at: RESET_SECONDS, rate_limit_type: 'five_hour' } }),
      CLAUDE_ANSWER,
    ],
  ])
  assert.deepEqual(
    events.map(e => (e.type === 'retrying' ? [e.cause, e.resetsAt] : e.type)),
    [['service_unavailable', undefined], ['no_connection', undefined], ['usage_limit_reached', RESET_ISO], 'turn_completed'],
  )
  assert.ok(events.every(e => e.type !== 'retrying' || e.message.length > 0))
})

test('claude: conexao que voltou nao explica uma falha depois dela', async () => {
  const answered: Step = { type: 'assistant', message: { role: 'assistant', content: [] }, parent_tool_use_id: null }
  const [, nextTurn, sameTurn] = await converse('claude', [
    [claudeRetry('unknown', null), CLAUDE_ANSWER],
    claudeFailure('unknown', null),
    [claudeRetry('unknown', null), answered, ...claudeFailure('unknown', null)],
  ])
  assert.deepEqual(failure(nextTurn), { code: 'agent_error' })
  assert.deepEqual(failure(sameTurn), { code: 'agent_error' })
})

// ---------------------------------------------------------------------- Codex

// Windows as in RateLimitWindow: percentage used and the reset in Unix seconds.
function codexLimits(primary: [number, number | null] | null, secondary: [number, number | null] | null, reached: string | null = null): Step {
  const window = (value: [number, number | null] | null, minutes: number) =>
    value && { usedPercent: value[0], windowDurationMins: minutes, resetsAt: value[1] }
  return {
    method: 'account/rateLimits/updated',
    params: {
      rateLimits: {
        limitId: 'codex',
        limitName: null,
        primary: window(primary, 300),
        secondary: window(secondary, 10_080),
        credits: null,
        individualLimit: null,
        spendControlReached: null,
        planType: 'plus',
        rateLimitReachedType: reached,
      },
    },
  }
}

const codexError = (info: unknown) => ({ message: RAW_TEXT, codexErrorInfo: info, additionalDetails: RAW_TEXT, misalignment: null })

// A failure comes twice: in the error notification and in the turn that it ends.
function codexFailure(info: unknown): Step[] {
  const error = codexError(info)
  return [
    { method: 'error', params: { willRetry: false, error } },
    { complete: 'failed', error },
  ]
}

function codexRetry(info: unknown): Step {
  return { method: 'error', params: { willRetry: true, error: codexError(info) } }
}

test('codex: cada causa vem do codexErrorInfo, e nao do texto', async () => {
  await assertCauses('codex', [
    ['login', codexFailure('unauthorized'), 'not_logged_in'],
    ['login recusado pelo servico', codexFailure({ httpConnectionFailed: { httpStatusCode: 401 } }), 'not_logged_in'],
    // The same value covers no credit, a plan without Codex and a limit whose details did not come.
    ['limite ou credito, sem mais detalhe', codexFailure('usageLimitExceeded'), 'out_of_credit'],
    ['teto da chave', codexFailure('apiKeySpendLimitExceeded'), 'out_of_credit'],
    ['teto do projeto', codexFailure('projectSpendLimitExceeded'), 'out_of_credit'],
    ['teto da empresa', codexFailure('organizationSpendLimitExceeded'), 'out_of_credit'],
    ['teto da rede da empresa', codexFailure('gatewaySpendLimitExceeded'), 'out_of_credit'],
    ['sobrecarregado', codexFailure('serverOverloaded'), 'service_unavailable'],
    ['fora do ar', codexFailure('internalServerError'), 'service_unavailable'],
    ['muitos pedidos', codexFailure('rateLimitExceeded'), 'service_unavailable'],
    ['desistiu de tentar', codexFailure({ responseTooManyFailedAttempts: { httpStatusCode: 429 } }), 'service_unavailable'],
    ['sem internet', codexFailure({ httpConnectionFailed: { httpStatusCode: null } }), 'no_connection'],
    ['conexao que nao abriu', codexFailure({ responseStreamConnectionFailed: { httpStatusCode: null } }), 'no_connection'],
    ['conexao que caiu', codexFailure({ responseStreamDisconnected: { httpStatusCode: null } }), 'no_connection'],
    ['conversa longa demais', codexFailure('contextWindowExceeded'), 'conversation_too_long'],
    ['outro', codexFailure('other'), 'agent_error'],
    ['valor que ainda nao existe', codexFailure('somethingNew'), 'agent_error'],
    ['sem causa', codexFailure(null), 'agent_error'],
  ])
})

test('codex: limite do plano volta quando a janela esgotada recomeca', async () => {
  // Codex sends the windows right before the error, which has no time of its own:
  // https://github.com/openai/codex/blob/rust-v0.180.0/codex-rs/core/src/session/turn.rs
  const cases: Array<[string, Step, object]> = [
    ['janela curta', codexLimits([100, RESET_SECONDS], [40, LATER_SECONDS]), { code: 'usage_limit_reached', resetsAt: RESET_ISO }],
    ['janela da semana', codexLimits([30, RESET_SECONDS], [100, LATER_SECONDS]), { code: 'usage_limit_reached', resetsAt: LATER_ISO }],
    // Both have to come back.
    ['as duas', codexLimits([100, RESET_SECONDS], [100, LATER_SECONDS]), { code: 'usage_limit_reached', resetsAt: LATER_ISO }],
    ['uma delas sem hora', codexLimits([100, RESET_SECONDS], [100, null]), { code: 'usage_limit_reached' }],
    ['hora que ja passou', codexLimits([100, 1], null), { code: 'usage_limit_reached' }],
    ['nenhuma esgotada', codexLimits([30, RESET_SECONDS], [40, LATER_SECONDS]), { code: 'out_of_credit' }],
    // Waiting does not bring these back, whatever the windows say.
    ['credito da empresa', codexLimits([100, RESET_SECONDS], null, 'workspace_member_credits_depleted'), { code: 'out_of_credit' }],
    ['teto da empresa', codexLimits([100, RESET_SECONDS], null, 'workspace_owner_usage_limit_reached'), { code: 'out_of_credit' }],
  ]
  const turns = await converse('codex', cases.map(([, limits]) => [limits, ...codexFailure('usageLimitExceeded')]))
  assert.deepEqual(
    cases.map(([name], i) => [name, failure(turns[i])]),
    cases.map(([name, , expected]) => [name, expected]),
  )
})

test('codex: uso alto que ainda nao acabou nao e erro nem interrompe a resposta', async () => {
  const [events] = await converse('codex', [[codexLimits([96, RESET_SECONDS], null), { complete: 'completed' }]])
  assert.deepEqual(events.map(e => e.type), ['turn_completed'])
})

test('codex: tentativa que o programa vai repetir nao e falha, e diz a causa', async () => {
  // Without internet Codex keeps trying and never fails, so this is the only news the person gets:
  // https://github.com/openai/codex/blob/rust-v0.180.0/codex-rs/core/src/responses_retry.rs
  const [events] = await converse('codex', [
    [
      codexRetry({ responseStreamDisconnected: { httpStatusCode: null } }),
      codexRetry('serverOverloaded'),
      { complete: 'completed' },
    ],
  ])
  assert.deepEqual(
    events.map(e => (e.type === 'retrying' ? e.cause : e.type)),
    ['no_connection', 'service_unavailable', 'turn_completed'],
  )
})

test('codex: fim atrasado de uma resposta nao atrapalha a parada da que esta em andamento', async () => {
  // Codex guards its own state against this order: "A late terminal event must preserve the newer turn's
  // requests" (codex-rs/app-server/src/bespoke_event_handling.rs).
  const answer = { method: 'item/agentMessage/delta', params: { delta: 'Pensando...' } }
  const run = await open('codex', [['hold_end', 'wait_for_stop'], [answer, 'wait_for_stop', 'end_held']])
  try {
    await run.session.sendPrompt('oi')
    await run.session.interrupt()
    await run.session.sendPrompt('oi')
    await run.until(() => run.events.some(isTurnEnd), 'the late end of the first turn')
    await run.session.interrupt()
    await run.until(() => run.events.filter(isTurnEnd).length === 2, 'the end of the second turn')
    assert.deepEqual(
      run.events.filter(isTurnEnd).map(e => e.type === 'turn_completed' && [e.interrupted, e.text]),
      [[true, ''], [true, 'Pensando...']],
    )
  } finally {
    await run.close()
  }
})

test('codex: parada que chega junto com o fim da resposta nao vira erro', async () => {
  // The turn ends while turn/interrupt is on its way, so Codex refuses it: there is nothing to stop.
  const run = await open('codex', [['end_before_stop']])
  try {
    await run.session.sendPrompt('oi')
    await run.session.interrupt()
    assert.deepEqual(run.events.map(e => e.type), ['turn_completed'])
  } finally {
    await run.close()
  }
})

// ----------------------------------------------------------------------- Both

for (const agent of ['claude', 'codex'] as const) {
  test(`${agent}: parar enquanto o programa tenta de novo e parada, e nao erro`, async () => {
    const retry = agent === 'claude' ? claudeRetry('unknown', null) : codexRetry({ responseStreamDisconnected: { httpStatusCode: null } })
    const [events] = await converse(agent, [[retry, 'wait_for_stop']])
    assert.deepEqual(events.map(e => e.type), ['retrying', 'turn_completed'])
    assert.ok(events[1].type === 'turn_completed' && events[1].interrupted)
  })

  test(`${agent}: consulta de login que falha nao vira falta de login`, async () => {
    const status = await checkAgentStatus(agent, fakeOptions(agent, { FAKE_AGENT_AUTH: 'unreadable' }))
    assert.equal(status.available, true)
    assert.equal(status.loggedIn, false)
    assert.equal(status.error?.code, 'agent_error')
  })
}

test('Ponte: pedido recusado responde a causa em portugues, sem o texto do programa', async () => {
  const mcp = await startFakeMcpServer()
  const child = spawn(process.execPath, [resolve(here, '../process.ts')], { stdio: ['pipe', 'pipe', 'inherit'], windowsHide: true })
  assert.ok(child.stdin && child.stdout)
  const lines: string[] = []
  const waiting = new Map<string, (reply: Record<string, any>) => void>()
  createInterface({ input: child.stdout, crlfDelay: Infinity }).on('line', line => {
    lines.push(line)
    const message = JSON.parse(line)
    waiting.get(message.id)?.(message)
  })
  const ask = (request: { id: string; op: string } & Record<string, unknown>) =>
    new Promise<Record<string, any>>((done, fail) => {
      const timer = setTimeout(() => fail(new Error(`No reply to ${request.id}`)), 5000)
      waiting.set(request.id, reply => {
        clearTimeout(timer)
        done(reply)
      })
      child.stdin?.write(`${JSON.stringify(request)}\n`)
    })
  const start = (id: string, agent: AgentKind, env: Record<string, string>) =>
    ask({ id, op: 'start', agent, mcp: { url: mcp.url, token: mcp.token }, options: fakeOptions(agent, env) })
  try {
    const old = await start('old', 'claude', { FAKE_AGENT_VERSION: '1.0.0 (Claude Code)' })
    assert.deepEqual([old.ok, old.error.code], [false, 'agent_outdated'])

    assert.equal((await start('codex', 'codex', { FAKE_AGENT_TURNS: JSON.stringify([[{ refuse: RAW_TEXT }]]) })).ok, true)
    const refused = await ask({ id: 'refused', op: 'prompt', text: 'oi' })
    assert.deepEqual([refused.ok, refused.error.code], [false, 'agent_error'])
    assert.match(refused.error.message, /Codex/)
    for (const secret of [...PRIVATE, mcp.token]) {
      assert.ok(!lines.join('\n').includes(JSON.stringify(secret).slice(1, -1)), lines.join('\n'))
    }
    await ask({ id: 'bye', op: 'shutdown' })
  } finally {
    if (child.exitCode === null) child.kill('SIGKILL')
    await mcp.close()
  }
})
