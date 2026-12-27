// RF-10, RF-11, RNF-06 (#463). Which models each agent offers, and how the choice of the person gets to it.
import assert from 'node:assert/strict'
import { spawn } from 'node:child_process'
import { existsSync, mkdtempSync, readFileSync, rmSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { dirname, join, resolve } from 'node:path'
import { createInterface } from 'node:readline'
import { test } from 'node:test'
import { fileURLToPath } from 'node:url'
import { AgentFailure } from '../errors.ts'
import {
  listAgentModels,
  startAgentSession,
  type AgentKind,
  type AgentSession,
  type BridgeEvent,
  type Effort,
  type ModelChoice,
} from '../index.ts'
import { startFakeMcpServer } from './fakeMcpServer.ts'

const here = dirname(fileURLToPath(import.meta.url))
const allEfforts: Effort[] = ['low', 'medium', 'high', 'xhigh', 'max']

type Input = { type: string; request?: { subtype: string; [field: string]: unknown }; message?: { content: string } }

function agentOptions(agent: AgentKind, env: Record<string, string> = {}) {
  return {
    command: process.execPath,
    commandArgsPrefix: [resolve(here, agent === 'claude' ? 'fakeClaude.mjs' : 'fakeCodex.mjs')],
    env,
    allowUnverifiedCodex: true,
  }
}

async function withFolder(run: (folder: string) => Promise<void>) {
  const folder = mkdtempSync(join(tmpdir(), 'deejai-models-'))
  try {
    await run(folder)
  } finally {
    rmSync(folder, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
  }
}

/** What Claude Code got through its input, in order. */
function inputOf(file: string): Input[] {
  if (!existsSync(file)) return []
  return readFileSync(file, 'utf8').split('\n').filter(Boolean).map(line => JSON.parse(line) as Input)
}

/** The same, in short: the choices and the texts. */
function heard(file: string) {
  return inputOf(file).map(({ type, request, message }) => {
    if (type === 'user') return `text ${message?.content}`
    if (request?.subtype === 'set_model') return `model ${request.model ?? 'default'}`
    if (request?.subtype === 'apply_flag_settings') return `settings ${JSON.stringify(request.settings)}`
    return request?.subtype
  })
}

async function withSession(
  agent: AgentKind,
  env: Record<string, string>,
  run: (
    session: AgentSession,
    ask: (text: string, choice?: ModelChoice) => Promise<BridgeEvent>,
    ended: Promise<void>,
  ) => Promise<void>,
  more: { modelTimeoutMs?: number } = {},
) {
  const mcp = await startFakeMcpServer()
  const ends: BridgeEvent[] = []
  let wake = () => {}, end = () => {}
  const ended = new Promise<void>(resume => (end = resume))
  try {
    const session = await startAgentSession({
      agent,
      mcp: { url: mcp.url, token: mcp.token },
      onEvent: event => {
        if (event.type === 'stopped') end()
        if (event.type !== 'turn_completed' && event.type !== 'error') return
        ends.push(event)
        wake()
      },
      ...agentOptions(agent, env),
      ...more,
    })
    const ask = async (text: string, choice?: ModelChoice) => {
      const before = ends.length
      await session.sendPrompt(text, choice)
      // The limit of the test itself ends a wait that is lost.
      while (ends.length === before) await new Promise<void>(resume => (wake = resume))
      return ends[before]
    }
    try {
      await run(session, ask, ended)
    } finally {
      await session.stop()
    }
  } finally {
    await mcp.close()
  }
}

const refusedModel = (error: unknown) => error instanceof AgentFailure && error.agentError.code === 'model_refused'

test('claude: a lista vem do programa, sem níveis nem nomes que o app não entende', { timeout: 8000 }, async () => {
  assert.deepEqual(await listAgentModels('claude', agentOptions('claude')), [
    // What the entry called "default" points to. That entry is not a model of its own.
    { id: 'opus', name: 'Opus 5.6', efforts: allEfforts, isDefault: true, isOld: false },
    { id: 'sonnet', name: 'Sonnet 5.6', efforts: allEfforts, isDefault: false, isOld: false },
    { id: 'claude-haiku-4-5-20251001', name: 'Haiku 4.5', efforts: [], isDefault: false, isOld: true },
  ])
})

test('claude: buscar a lista não faz pedido à IA e mantém o isolamento (RNF-06)', { timeout: 8000 }, async () => {
  await withFolder(async folder => {
    const input = join(folder, 'input.jsonl'), report = join(folder, 'report.json')
    const models = await listAgentModels('claude', agentOptions('claude', { FAKE_AGENT_INPUT: input, FAKE_AGENT_REPORT: report }))
    assert.ok(models.length > 0)
    assert.deepEqual(heard(input), ['initialize'])

    const { argv, cwd, envSnapshot } = JSON.parse(readFileSync(report, 'utf8')) as {
      argv: string[]
      cwd: string
      envSnapshot: Record<string, string | null>
    }
    assert.equal(argv[argv.indexOf('--tools') + 1], '')
    for (const option of ['--restricted', '--strict-mcp-config', '--disable-slash-commands', '--no-chrome', '--no-session-persistence']) {
      assert.ok(argv.includes(option), option)
    }
    assert.equal(argv[argv.indexOf('--permission-mode') + 1], 'dontAsk')
    assert.equal(envSnapshot.ENABLE_CLAUDEAI_MCP_SERVERS, 'false')
    assert.equal(envSnapshot.CLAUDE_CODE_DISABLE_CLAUDE_MDS, '1')
    assert.equal(existsSync(cwd), false, 'a pasta da consulta ficou para trás')
  })
})

test('claude: sem resposta, com erro ou em outro formato, não há lista e nada falha', { timeout: 15_000 }, async () => {
  const answers = {
    silent: 'silent',
    error: 'error',
    empty: '{}',
    noList: '{"models":{"opus":true}}',
    strangeEntries: '{"models":[null,7,"opus",{"value":3,"displayName":"x"},{"value":"opus"}]}',
  }
  for (const [name, answer] of Object.entries(answers)) {
    const started = Date.now()
    const options = { ...agentOptions('claude', { FAKE_CLAUDE_MODELS: answer }), modelTimeoutMs: 500 }
    assert.deepEqual(await listAgentModels('claude', options), [], name)
    assert.ok(Date.now() - started < 4000, name)
  }
  assert.deepEqual(await listAgentModels('claude', { command: 'deejai-programa-que-nao-existe' }), [])
  // The same question to a program that answers, so that none of the above is empty for another reason.
  assert.equal((await listAgentModels('claude', agentOptions('claude'))).length, 3)
})

test('claude: a escolha chega antes do pedido, só quando muda, e volta ao padrão', { timeout: 10_000 }, async () => {
  await withFolder(async folder => {
    const input = join(folder, 'input.jsonl')
    await withSession('claude', { FAKE_AGENT_INPUT: input }, async (_session, ask) => {
      const ends = [
        await ask('um'),
        await ask('dois', { model: 'sonnet', effort: 'high' }),
        await ask('três', { model: 'sonnet', effort: 'high' }),
        await ask('quatro', { model: 'sonnet' }),
        await ask('cinco'),
      ]
      assert.deepEqual(ends.map(end => end.type), Array(5).fill('turn_completed'))
    })
    assert.deepEqual(heard(input), [
      // Who never chose has the program exactly as before.
      'text um',
      'model sonnet',
      'settings {"effortLevel":"high"}',
      'text dois',
      'text três',
      'settings {"effortLevel":null}',
      'text quatro',
      'model default',
      'text cinco',
    ])
  })
})

test('claude: modelo que o programa recusa não leva o pedido, e a conversa segue com o padrão', { timeout: 10_000 }, async () => {
  await withFolder(async folder => {
    const input = join(folder, 'input.jsonl')
    await withSession('claude', { FAKE_AGENT_INPUT: input }, async (session, ask) => {
      await assert.rejects(session.sendPrompt('perdido', { model: 'opus-antigo' }), refusedModel)
      assert.equal((await ask('de novo')).type, 'turn_completed')
    })
    const texts = heard(input).filter(line => line?.startsWith('text'))
    assert.deepEqual(texts, ['text de novo'])
  })
})

test('claude: depois de uma recusa, o próximo pedido diz de novo o que quer, porque a troca pode ter valido', { timeout: 10_000 }, async () => {
  const cases = [
    { env: { FAKE_CLAUDE_MODELS: 'ok' }, refused: { model: 'opus-antigo' }, first: 'model opus-antigo', again: 'model default' },
    { env: { FAKE_CLAUDE_MODELS: 'no_effort' }, refused: { effort: 'high' as Effort }, first: 'settings {"effortLevel":"high"}', again: 'settings {"effortLevel":null}' },
  ]
  for (const { env, refused, first, again } of cases) {
    await withFolder(async folder => {
      const input = join(folder, 'input.jsonl')
      await withSession('claude', { FAKE_AGENT_INPUT: input, ...env }, async (session, ask) => {
        await assert.rejects(session.sendPrompt('perdido', refused), refusedModel)
        assert.equal((await ask('de novo')).type, 'turn_completed')
        assert.equal((await ask('mais um')).type, 'turn_completed')
      })
      // Once it is accepted, nothing is sent again.
      assert.deepEqual(heard(input), [first, again, 'text de novo', 'text mais um'])
    })
  }
})

test('claude: cada recusa diz a causa que o programa deu, e só culpa a conta quando é ela', { timeout: 10_000 }, async () => {
  const account = ['model_refused', 'A sua conta do Claude não pode usar este modelo agora.']
  const cases: [string, ModelChoice, string[]][] = [
    ['not_found', { model: 'opus-antigo' }, account],
    ['check_rejected', { model: 'opus-antigo' }, account],
    ['check_unreachable', { model: 'opus-antigo' }, ['no_connection', 'O Claude Code não conseguiu falar com o serviço pela internet.']],
    ['check_server_error', { model: 'opus-antigo' }, ['service_unavailable', 'O serviço do Claude está sobrecarregado ou fora do ar.']],
    // Any other one, also of the versions that give no cause.
    ['', { model: 'opus-antigo' }, ['model_refused', 'O Claude Code não aceitou este modelo.']],
    ['algo_novo', { model: 'opus-antigo' }, ['model_refused', 'O Claude Code não aceitou este modelo.']],
    ['', { effort: 'high' }, ['model_refused', 'O Claude Code não aceitou este esforço.']],
  ]
  await Promise.all(cases.map(async ([cause, choice, wanted]) => {
    const env = { FAKE_CLAUDE_REFUSAL: cause, FAKE_CLAUDE_MODELS: choice.effort ? 'no_effort' : 'ok' }
    await withSession('claude', env, async (session, ask) => {
      const error = await session.sendPrompt('perdido', choice).catch((error: unknown) => error)
      assert.ok(error instanceof AgentFailure, cause)
      assert.deepEqual([error.agentError.code, error.agentError.message], wanted, cause)
      assert.equal((await ask('de novo')).type, 'turn_completed', cause)
    })
  }))
})

test('claude: a troca espera um programa lento, e o app espera mais do que ela', { timeout: 5000 }, async () => {
  // In a slow computer, only opening 2.1.259 took 7.5 s, and the first change waits for that.
  const { MODEL_SWITCH_TIMEOUT_MS: change } = (await import('../models.ts')) as { MODEL_SWITCH_TIMEOUT_MS?: number }
  assert.ok(change !== undefined && change >= 30_000, String(change))
  const app = /int promptMs = (\d+);/.exec(readFileSync(resolve(here, '../BridgeAgentLink.h'), 'utf8'))
  assert.ok(Number(app?.[1]) >= change + 5000, app?.[1])
})

test('claude: quando a troca encerra a conversa, a pessoa lê que a próxima não lembra do que foi dito', { timeout: 5000 }, async () => {
  await withSession('claude', { FAKE_CLAUDE_MODELS: 'silent' }, async session => {
    const error = await session.sendPrompt('perdido', { model: 'sonnet' }).catch((error: unknown) => error)
    assert.ok(error instanceof AgentFailure)
    const { code, message, hint } = error.agentError
    assert.deepEqual([code, message], ['model_refused', 'O Claude Code não confirmou a troca de modelo, e a conversa terminou.'])
    assert.match(hint, /não lembra do que foi dito/)
  }, { modelTimeoutMs: 300 })
})

test('claude: programa que não responde à troca não deixa o pedido preso nem o envia com outro modelo', { timeout: 10_000 }, async () => {
  await withFolder(async folder => {
    const input = join(folder, 'input.jsonl')
    const env = { FAKE_AGENT_INPUT: input, FAKE_CLAUDE_MODELS: 'silent' }
    await withSession('claude', env, async session => {
      await assert.rejects(session.sendPrompt('perdido', { model: 'sonnet' }), error => error instanceof AgentFailure)
    }, { modelTimeoutMs: 500 })
    assert.deepEqual(heard(input), ['model sonnet'])
  })
})

test('claude: sem saber qual modelo ficou, a conversa termina, e a próxima começa com o padrão', { timeout: 10_000 }, async () => {
  // A program that stops answering in the middle, and one that refuses to go back to the default.
  for (const variant of ['silent', 'no_default']) {
    await withFolder(async folder => {
      const input = join(folder, 'input.jsonl'), env = { FAKE_AGENT_INPUT: input, FAKE_CLAUDE_MODELS: variant }
      await withSession('claude', env, async (session, ask, ended) => {
        if (variant === 'no_default') assert.equal((await ask('um', { model: 'sonnet' })).type, 'turn_completed')
        const choice = variant === 'silent' ? { model: 'sonnet' } : {}
        await assert.rejects(session.sendPrompt('perdido', choice), refusedModel)
        await ended
      }, { modelTimeoutMs: 300 })
      const before = heard(input)
      assert.ok(!before.includes('text perdido'), variant)
      await withSession('claude', env, async (_session, ask) => {
        assert.equal((await ask('de novo')).type, 'turn_completed')
      })
      assert.deepEqual(heard(input).slice(before.length), ['text de novo'], variant)
    })
  }
})

test('claude: modelo que a conta recusa tem uma frase que diz o que fazer', { timeout: 10_000 }, async () => {
  const text = 'There is an issue with the selected model (sonnet). It may not exist or you may not have access to it.'
  const turns = [[
    { type: 'assistant', message: { type: 'message', role: 'assistant', content: [{ type: 'text', text }] }, error: 'model_not_found' },
    { type: 'result', subtype: 'success', is_error: true, api_error_status: 404, result: text, terminal_reason: 'api_error' },
  ]]
  await withSession('claude', { FAKE_AGENT_TURNS: JSON.stringify(turns) }, async (_session, ask) => {
    const end = await ask('oi', { model: 'sonnet' })
    assert.ok(end.type === 'error')
    assert.deepEqual(end.error, {
      code: 'model_refused',
      message: 'A sua conta do Claude não pode usar este modelo agora.',
      hint: 'Escolha outro modelo ou volte ao padrão e envie o pedido de novo.',
    })
    assert.equal((await ask('de novo')).type, 'turn_completed')
  })
})

test('Nome de modelo ou esforço estranho nunca chega ao programa', { timeout: 15_000 }, async () => {
  await withFolder(async folder => {
    const input = join(folder, 'input.jsonl')
    await withSession('claude', { FAKE_AGENT_INPUT: input }, async session => {
      const names = ['', ' ', '--settings=x', '-p', 'opus --x', 'opus"&calc', '%PATH%', 'a\nb', 'a\u0000b', '$(x)', 'ó', 'a'.repeat(500)]
      for (const model of names) {
        const result = await session.sendPrompt('oi', { model }).catch((error: unknown) => error)
        assert.ok(refusedModel(result), JSON.stringify(model))
      }
      const effort = 'ultracode' as Effort
      await assert.rejects(session.sendPrompt('oi', { model: 'sonnet', effort }), refusedModel)
    })
    assert.deepEqual(heard(input), [])
  })
  // The names that the clouds and the long context use still work.
  const raw = ['opus[1m]', 'us.anthropic.claude-opus-5-6-v1:0', 'claude-opus-5@20260801', 'arn:aws:bedrock:us-east-1:1:inference-profile/x']
  const models = raw.map(value => ({ value, resolvedModel: value, displayName: value }))
  const listed = await listAgentModels('claude', agentOptions('claude', { FAKE_CLAUDE_MODELS: JSON.stringify({ models }) }))
  assert.deepEqual(listed.map(({ id }) => id), raw)
})

test('claude: parar enquanto o modelo muda não envia o pedido depois', { timeout: 10_000 }, async () => {
  await withFolder(async folder => {
    const input = join(folder, 'input.jsonl')
    await withSession('claude', { FAKE_AGENT_INPUT: input }, async (session, ask) => {
      const sending = session.sendPrompt('parado', { model: 'sonnet' }).catch(() => {})
      await session.interrupt()
      await sending
      assert.equal((await ask('outro', { model: 'sonnet' })).type, 'turn_completed')
    })
    assert.deepEqual(heard(input).filter(line => line?.startsWith('text')), ['text outro'])
  })
})

test('A ponte responde ao Parar na hora, mesmo com a troca de modelo sem resposta', { timeout: 10_000 }, async () => {
  const mcp = await startFakeMcpServer()
  const child = spawn(process.execPath, [resolve(here, '../process.ts')], { stdio: ['pipe', 'pipe', 'ignore'], windowsHide: true })
  const order: string[] = []
  let wake = () => {}
  createInterface({ input: child.stdout!, crlfDelay: Infinity }).on('line', line => {
    const { id } = JSON.parse(line) as { id?: string }
    if (id) order.push(id)
    wake()
  })
  const send = (id: string, fields: object) => child.stdin!.write(`${JSON.stringify({ id, ...fields })}\n`)
  const answerTo = async (id: string) => {
    while (!order.includes(id)) await new Promise<void>(resume => (wake = resume))
  }
  try {
    const options = { ...agentOptions('claude', { FAKE_CLAUDE_MODELS: 'silent' }), modelTimeoutMs: 1500 }
    send('conversa', { op: 'start', agent: 'claude', mcp: { url: mcp.url, token: mcp.token }, options })
    await answerTo('conversa')
    send('pedido', { op: 'prompt', text: 'oi', model: 'sonnet' })
    send('parar', { op: 'interrupt' })
    await answerTo('pedido')
    assert.deepEqual(order, ['conversa', 'parar', 'pedido'])
  } finally {
    child.kill('SIGKILL')
    await mcp.close()
  }
})

test('codex: a mesma lista, com o padrão dele e sem os níveis que não servem à Sala', { timeout: 8000 }, async () => {
  assert.deepEqual(await listAgentModels('codex', agentOptions('codex')), [
    { id: 'gpt-6.1-sol', name: 'GPT-6.1 Sol', efforts: ['low', 'medium', 'high'], isDefault: true, isOld: false },
    { id: 'gpt-5.5', name: 'GPT-5.5', efforts: ['low', 'medium'], isDefault: false, isOld: true },
  ])
  assert.deepEqual(await listAgentModels('codex', agentOptions('codex', { FAKE_CODEX_MODELS: 'error' })), [])
  // Locked in the app: not even the list opens it.
  assert.deepEqual(await listAgentModels('codex', { ...agentOptions('codex'), allowUnverifiedCodex: false }), [])
})

test('codex: a escolha vai em cada pedido e volta ao que a conversa tinha', { timeout: 10_000 }, async () => {
  await withFolder(async folder => {
    const report = join(folder, 'report.json')
    await withSession('codex', { FAKE_AGENT_REPORT: report }, async (_session, ask) => {
      await ask('um')
      await ask('dois', { model: 'gpt-5.5', effort: 'low' })
      await ask('três')
    })
    const { turns } = JSON.parse(readFileSync(report, 'utf8')) as { turns: { model?: string; effort?: string }[] }
    // Codex keeps what a turn brings for the next ones, so going back has to say where to.
    assert.deepEqual(turns.map(({ model, effort }) => [model, effort]), [
      [undefined, undefined],
      ['gpt-5.5', 'low'],
      ['gpt-da-pessoa', 'high'],
    ])
  })
})

test('A ponte responde a lista por pedido próprio, sem segurar a conversa', { timeout: 10_000 }, async () => {
  await withFolder(async folder => {
    const input = join(folder, 'input.jsonl')
    const mcp = await startFakeMcpServer()
    const child = spawn(process.execPath, [resolve(here, '../process.ts')], { stdio: ['pipe', 'pipe', 'ignore'], windowsHide: true })
    const answers = new Map<string, Record<string, unknown>>()
    let wake = () => {}
    createInterface({ input: child.stdout!, crlfDelay: Infinity }).on('line', line => {
      const answer = JSON.parse(line) as { id?: string }
      if (answer.id) answers.set(answer.id, answer)
      wake()
    })
    const send = (id: string, fields: object) => child.stdin!.write(`${JSON.stringify({ id, agent: 'claude', ...fields })}\n`)
    const answerTo = async (id: string) => {
      while (!answers.has(id)) await new Promise<void>(resume => (wake = resume))
      return answers.get(id)!
    }
    try {
      send('lenta', { op: 'models', options: { ...agentOptions('claude', { FAKE_CLAUDE_MODELS: 'silent' }), modelTimeoutMs: 3000 } })
      send('conversa', { op: 'start', mcp: { url: mcp.url, token: mcp.token }, options: agentOptions('claude', { FAKE_AGENT_INPUT: input }) })
      assert.equal((await answerTo('conversa')).ok, true)
      send('pedido', { op: 'prompt', text: 'oi', model: 'sonnet', effort: 'max' })
      assert.equal((await answerTo('pedido')).ok, true)
      assert.equal(answers.has('lenta'), false, 'a conversa esperou a lista')
      send('lista', { op: 'models', options: agentOptions('claude') })
      const { ok, models } = (await answerTo('lista')) as { ok: boolean; models?: { id: string }[] }
      assert.equal(ok, true)
      assert.deepEqual(models?.map(({ id }) => id), ['opus', 'sonnet', 'claude-haiku-4-5-20251001'])
      const late = await answerTo('lenta')
      assert.deepEqual([late.ok, late.models], [true, []])
      assert.deepEqual(heard(input).slice(0, 2), ['model sonnet', 'settings {"effortLevel":"max"}'])
    } finally {
      child.kill('SIGKILL')
      await mcp.close()
    }
  })
})
