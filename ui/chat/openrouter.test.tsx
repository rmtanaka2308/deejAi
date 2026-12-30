// Acceptance tests for OpenRouter (#599, RF-10, RF-11) on the UI side, without touching C++ or real credentials.
import { renderToStaticMarkup } from 'react-dom/server'
import { describe, expect, it } from 'vitest'
import { ChatDock } from '../components/ChatDock'
import { ChatTurn } from '../components/ChatTurn'
import { Choice, Guide } from '../components/SetupGuide'
import type { ChatAgent, ChatModel, ChatTurn as Turn } from '../contract.generated'
import { scenes } from '../room/scenes'
import { modelRows } from './models'
import { missedText, solutionText, stateText, stepOf } from './setup'
import type { ChatState } from './state'
import { agentNames, modelSpoken } from './texts'

const text = (html: string) => html.replace(/<[^>]+>/g, ' ').replaceAll('&quot;', '"').replace(/\s+/g, ' ').trim()
const noop = async () => true
const noopSync = () => {}

const freeModel = (id: string, name: string, rest: Partial<ChatModel> = {}): ChatModel =>
  ({ id, name, efforts: [], isDefault: false, isOld: false, ...rest })

const openRouterAgent = (change: Partial<ChatAgent> = {}): ChatAgent => ({
  agent: 'openrouter',
  ready: true,
  models: [
    freeModel('openrouter/free', 'OpenRouter Free', { isDefault: true }),
    freeModel('meta-llama/llama-3.3-70b-instruct:free', 'Llama 3.3 70B Free'),
  ],
  ...change,
})

const chatWith = (agents: ChatAgent[], rest: Partial<ChatState> = {}): ChatState =>
  ({ system: 'windows', agents, askFirst: false, turns: [], ...rest })

function showDock(chat: ChatState) {
  const html = renderToStaticMarkup(<ChatDock chat={chat} act={noop} room={scenes.playing.state} opened>{null}</ChatDock>)
  const [, tag = '', inside = ''] = /(<button[^>]*aria-haspopup="dialog"[^>]*>)(.*?)<\/button>/.exec(html) ?? []
  return {
    html,
    text: text(html),
    opener: { name: /aria-label="([^"]*)"/.exec(tag)?.[1], shown: text(inside) },
    buttons: [...html.matchAll(/<button[^>]*>(.*?)<\/button>/g)].map(([, content]) => text(content)),
  }
}

describe('OpenRouter identity and model filtering', () => {
  it('names OpenRouter without altering Claude Code or Codex', () => {
    expect(agentNames).toEqual({ claude: 'Claude Code', codex: 'Codex', openrouter: 'OpenRouter' })
  })

  it('lists only openrouter/free and :free models and ignores paid entries', () => {
    const chat = chatWith([
      openRouterAgent({
        models: [
          freeModel('openrouter/free', 'OpenRouter Free', { isDefault: true }),
          freeModel('openai/gpt-4o', 'GPT-4o (paid)'),
          freeModel('example/dj:online:free', 'Modelo com extra pago'),
          freeModel('meta-llama/llama-3.3-70b-instruct:free', 'Llama 3.3 70B Free'),
          freeModel('anthropic/claude-sonnet-4', 'Sonnet (paid)'),
        ],
      }),
    ], { agent: 'openrouter' })

    const { rows } = modelRows(chat, 'openrouter', '', false)
    expect(rows.map(row => row.name)).toEqual(['OpenRouter Free', 'Llama 3.3 70B Free'])
    expect(rows[0]).toMatchObject({ id: undefined, isDefault: true, isChosen: true })
    expect(rows[1]).toMatchObject({ id: 'meta-llama/llama-3.3-70b-instruct:free', isDefault: false, isChosen: false })
  })

  it('falls back to openrouter/free when the model list is absent or has only paid models', () => {
    for (const models of [undefined, [], [freeModel('openai/gpt-4o', 'GPT-4o (paid)')]]) {
      const chat = chatWith([openRouterAgent({ models })], { agent: 'openrouter' })
      const { rows } = modelRows(chat, 'openrouter', '', false)
      expect(rows).toEqual([
        { agent: 'openrouter', name: 'openrouter/free', isDefault: true, isOld: false, isChosen: true },
      ])
    }
  })

  it('does not include a chosen paid model when OpenRouter models are missing', () => {
    const chat = chatWith([
      openRouterAgent({ models: undefined, model: { id: 'openai/gpt-4o', name: 'GPT-4o' } }),
    ], { agent: 'openrouter' })
    const { rows } = modelRows(chat, 'openrouter', '', false)
    expect(rows.map(row => row.name)).toEqual(['openrouter/free'])
  })

  it('never shows effort for OpenRouter in the dock button or spoken label', () => {
    const agent = openRouterAgent({ effort: 'high', model: { id: 'meta-llama/llama-3.3-70b-instruct:free', name: 'Llama 3.3 70B Free' } })
    expect(modelSpoken(agent)).toBe('Modelo: Llama 3.3 70B Free')
    expect(showDock(chatWith([agent], { agent: 'openrouter' })).opener).toEqual({
      name: 'Modelo: Llama 3.3 70B Free',
      shown: 'Llama 3.3 70B Free',
    })

    const fallback = openRouterAgent({ models: undefined, effort: 'max' })
    expect(modelSpoken(fallback)).toBe('Modelo: openrouter/free')
    expect(showDock(chatWith([fallback], { agent: 'openrouter' })).opener).toEqual({
      name: 'Modelo: openrouter/free',
      shown: 'openrouter/free',
    })
  })

  it('shows unavailable model warning and Trocar de modelo button for OpenRouter', () => {
    const agent = openRouterAgent({
      model: { id: 'gone:free', name: 'Old Free' },
      modelProblem: { text: 'Este modelo gratuito não está mais disponível.', actions: ['chooseModel'] },
    })
    const page = showDock(chatWith([agent], { agent: 'openrouter', blocked: 'Escolha outro modelo.' }))
    expect(page.opener).toEqual({ name: 'Modelo: Old Free, não disponível', shown: 'Old Free' })
    expect(page.text).toContain('Este modelo gratuito não está mais disponível.')
    expect(page.buttons).toContain('Trocar de modelo')
  })
})

describe('OpenRouter privacy and free-only notices', () => {
  it('informs that conversation and tool results are sent to OpenRouter and providers, free only, no effort', () => {
    const page = showDock(chatWith([openRouterAgent()], { agent: 'openrouter' }))
    expect(page.text).toContain('OpenRouter')
    expect(page.text).toContain('resultados de ferramentas')
    expect(page.text).toContain('provedores')
    expect(page.text).toContain('openrouter/free')
    expect(page.text).toContain(':free')
    expect(page.text).toContain('sem esforço')
    expect(page.text).toContain('O áudio fica no computador.')
  })

  it('keeps the original welcome notice for Claude Code', () => {
    const page = showDock(chatWith([{ agent: 'claude', ready: true }], { agent: 'claude' }))
    expect(page.text).toContain('Ao enviar, o Claude Code recebe nomes das músicas, análise, fila e transições. O áudio fica no computador.')
    expect(page.text).not.toContain('OpenRouter')
  })
})

describe('OpenRouter status, errors and configuration guide', () => {
  it('maps OpenRouter states and actions without CLI login or install labels', () => {
    expect(stateText({ agent: 'openrouter', ready: true })).toBe('Pronto')
    expect(solutionText({ agent: 'openrouter', ready: true })).toBeUndefined()

    expect(stateText({ agent: 'openrouter', ready: false })).toBe('Verificando…')
    expect(solutionText({ agent: 'openrouter', ready: false })).toBeUndefined()

    const missingKey: ChatAgent = { agent: 'openrouter', ready: false, problem: { code: 'not_logged_in', text: 'Falta chave.', actions: ['checkAgents'] } }
    expect(stepOf(missingKey)).toBe('login')
    expect(stateText(missingKey)).toBe('Falta OPENROUTER_API_KEY')
    expect(solutionText(missingKey)).toBe('Configurar')
    expect(missedText('openrouter', 'login')).toContain('OPENROUTER_API_KEY')

    const notReleased: ChatAgent = { agent: 'openrouter', ready: false, problem: { code: 'agent_not_released', text: 'Bloqueado.', actions: [] } }
    expect(stateText(notReleased)).toBe('Ainda não liberado no deejAi')
    expect(solutionText(notReleased)).toBeUndefined()

    const slow: ChatAgent = { agent: 'openrouter', ready: false, problem: { code: 'agent_not_responding', text: 'Sem resposta.', actions: ['checkAgents'] } }
    expect(stateText(slow)).toBe('Não respondeu')
    expect(solutionText(slow)).toBe('Resolver')

    for (const code of ['no_connection', 'service_unavailable', 'usage_limit_reached', 'out_of_credit', 'account_blocked', 'agent_error', 'agent_not_installed', 'agent_outdated'] as const) {
      const status: ChatAgent = { agent: 'openrouter', ready: false, problem: { code, text: 'Erro.', actions: ['checkAgents'] } }
      expect(stateText(status)).toBe('Precisa de atenção')
      expect(solutionText(status)).toBe('Resolver')
    }

    // Claude and Codex keep their existing labels.
    expect(stateText({ agent: 'claude', ready: false, problem: { code: 'not_logged_in', text: '', actions: ['checkAgents'] } })).toBe('Falta entrar na conta')
    expect(solutionText({ agent: 'claude', ready: false, problem: { code: 'not_logged_in', text: '', actions: ['checkAgents'] } })).toBe('Entrar')
    expect(stateText({ agent: 'codex', ready: false, problem: { code: 'agent_not_installed', text: '', actions: ['checkAgents'] } })).toBe('Não instalado')
    expect(solutionText({ agent: 'codex', ready: false, problem: { code: 'agent_not_installed', text: '', actions: ['checkAgents'] } })).toBe('Instalar')
  })

  it('guides setting OPENROUTER_API_KEY before launch without asking for a secret or CLI login', () => {
    for (const [system, envExample] of [
      ['windows', 'Read-Host -AsSecureString'],
      ['linux', 'read -rs OPENROUTER_API_KEY'],
    ] as const) {
      const html = renderToStaticMarkup(
        <Guide agent="openrouter" step="login" system={system} checking={false} missed={false}
          status={{ agent: 'openrouter', ready: false, problem: { code: 'not_logged_in', text: 'Falta chave.', actions: ['checkAgents'] } }}
          onCheck={noopSync} onTalk={noopSync} say={noopSync} />,
      )
      const shown = text(html)
      expect(shown).toContain('OPENROUTER_API_KEY')
      expect(shown).toContain(envExample)
      expect(shown).toContain('mesmo terminal')
      expect(shown).toContain('conta padrão única')
      expect(shown).toContain('sem pasta')
      expect(shown).toContain('sem login por CLI')
      expect(shown).toContain('resultados de ferramentas')
      expect(shown).toContain('provedores')
      expect(shown).toContain('openrouter/free')
      expect(shown).toContain(':free')
      expect(shown).toContain('sem esforço')
      expect(html).not.toMatch(/<input\b/i)
      expect(html).not.toMatch(/<a\b[^>]*href=/i)
      expect(shown).not.toMatch(/codex login|claude auth login|install\.ps1|install\.sh/i)
    }
  })

  it('shows ready and error states in OpenRouter Guide without unapproved links or secret inputs', () => {
    const readyHtml = renderToStaticMarkup(
      <Guide agent="openrouter" step="ready" system="windows" checking={false} missed={false}
        status={openRouterAgent()} onCheck={noopSync} onTalk={noopSync} say={noopSync} />,
    )
    expect(text(readyHtml)).toContain('Tudo pronto')
    expect(text(readyHtml)).toContain('Conversar com o OpenRouter')
    expect(text(readyHtml)).toContain('resultados de ferramentas')
    expect(text(readyHtml)).toContain('openrouter/free')

    const errorHtml = renderToStaticMarkup(
      <Guide agent="openrouter" step="error" system="windows" checking={false} missed={false}
        status={{ agent: 'openrouter', ready: false, problem: { code: 'service_unavailable', text: 'OpenRouter fora do ar.', hint: 'Tente de novo em instantes.', actions: ['checkAgents'] } }}
        onCheck={noopSync} onTalk={noopSync} say={noopSync} />,
    )
    expect(text(errorHtml)).toContain('OpenRouter fora do ar.')
    expect(text(errorHtml)).toContain('Tente de novo em instantes.')
    expect(errorHtml).not.toMatch(/<input\b/i)
    expect(errorHtml).not.toMatch(/<a\b[^>]*href=/i)
  })

  it('shows all three agents in Choice with OpenRouter privacy note, keeping two-agent note untouched', () => {
    const three = text(renderToStaticMarkup(<Choice agents={['claude', 'codex', 'openrouter']} onPick={noopSync} />))
    expect(three).toContain('Claude Code')
    expect(three).toContain('Codex')
    expect(three).toContain('OpenRouter')
    expect(three).toContain('resultados de ferramentas')
    expect(three).toContain('provedores')

    const two = text(renderToStaticMarkup(<Choice agents={['claude', 'codex']} onPick={noopSync} />))
    expect(two).toContain('A IA roda no seu computador, com a sua conta. O deejAi nunca vê a sua senha.')
    expect(two).not.toContain('OpenRouter')
  })

  it('labels the turn action Configurar for OpenRouter not_logged_in and keeps Entrar for Claude/Codex', () => {
    const turn: Turn = {
      id: 't1',
      request: [{ kind: 'text', text: 'Oi' }],
      state: 'failed',
      answer: '',
      changes: [],
      problem: { code: 'not_logged_in', text: 'Falta chave.', actions: ['checkAgents'] },
    }
    const openRouterTurn = text(renderToStaticMarkup(
      <ChatTurn agent="openrouter" turn={turn} last day="x" act={noop} onChoose={noopSync} onEnter={noopSync} />,
    ))
    expect(openRouterTurn).toContain('Configurar')
    expect(openRouterTurn).not.toContain('Entrar')

    const claudeTurn = text(renderToStaticMarkup(
      <ChatTurn agent="claude" turn={turn} last day="x" act={noop} onChoose={noopSync} onEnter={noopSync} />,
    ))
    expect(claudeTurn).toContain('Entrar')
  })
})
