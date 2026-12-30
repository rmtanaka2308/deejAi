// Acceptance tests of the settings and of the guide that helps to install the AI and to enter the account (#456), in a real
// page. Part of testScreen.tsx, with the false engine of testChat.tsx: it keeps what was asked, and the test says what
// the app found. Nothing here looks for a program, runs a command or touches an account.
import { flushSync } from 'react-dom'
import { chatScenes } from '../chat/scenes'
import type { ChatState } from '../chat/state'
import type { ChatAgent, ChatAgentKind, ChatProblemCode, ChatSystem } from '../contract.generated'
import { scenes } from '../room/scenes'
import { button, frames, soon, type Expect } from './openRoom'
import { openChat } from './testChat'
import { focusOn, press } from './testScreen'

/** The text of a problem always points to the wrong cause, because only the code may choose the step. */
const lie = 'Você não está conectado. Instale, atualize e faça login.', hint = 'Dica que veio da ponte.'
const without = (agent: ChatAgentKind, code: ChatProblemCode): ChatAgent =>
  ({ agent, ready: false, problem: { code, text: lie, hint, actions: ['checkAgents'] } })
const ready = (agent: ChatAgentKind): ChatAgent => ({ agent, ready: true })
const checking = (agent: ChatAgentKind): ChatAgent => ({ agent, ready: false })
const locked = without('codex', 'agent_not_released')

function chatWith(agents: ChatAgent[], rest: Partial<ChatState> = {}): ChatState {
  const chosen = agents.find(({ agent }) => agent === rest.agent)
  return { system: 'windows', agents, askFirst: false, turns: [], blocked: chosen?.ready ? undefined : 'Escolha um agente para conversar.', ...rest }
}

type CliAgent = Exclude<ChatAgentKind, 'openrouter'>
const names: Record<CliAgent, string> = { claude: 'Claude Code', codex: 'Codex' }
const request = 'Coloque algo mais calmo'
const help: Record<CliAgent, string> = { claude: 'https://code.claude.com/docs/en/troubleshoot-install', codex: 'https://learn.chatgpt.com/docs/codex/cli' }
/** The approved commands (docs/design/configuracoes.md). */
const commands: Record<CliAgent, Record<ChatSystem, { install: string, path: string }> & { login: string, update: string, success: string }> = {
  claude: {
    login: 'claude auth login', update: 'claude update', success: 'successfully installed',
    windows: { install: 'irm https://claude.ai/install.ps1 | iex', path: '& "$HOME\\.local\\bin\\claude.exe" auth login' },
    linux: { install: 'curl -fsSL https://claude.ai/install.sh | bash', path: '~/.local/bin/claude auth login' },
  },
  codex: {
    login: 'codex login', update: 'codex update', success: 'installed successfully',
    windows: {
      install: 'powershell -ExecutionPolicy ByPass -c "irm https://chatgpt.com/codex/install.ps1 | iex"',
      path: '& "$env:LOCALAPPDATA\\Programs\\OpenAI\\Codex\\bin\\codex.exe" login',
    },
    linux: { install: 'curl -fsSL https://chatgpt.com/codex/install.sh | sh', path: '~/.local/bin/codex login' },
  },
}

const box = (element: Element) => element.getBoundingClientRect()
const dialog = () => document.querySelector<HTMLElement>('[role="dialog"]')
const words = () => dialog()?.innerText ?? 'no window'
const title = () => document.getElementById(dialog()?.getAttribute('aria-labelledby') ?? '')?.innerText.trim() ?? 'no window'
const inside = (name: string) => dialog() ? button(dialog()!, name) : undefined
const codes = () => [...dialog()?.querySelectorAll('code') ?? []].map(({ textContent }) => textContent)
/** The state and the button of one AI in the settings. */
const row = (agent: CliAgent) => [...dialog()?.querySelectorAll('li') ?? []].find(({ innerText }) => innerText.includes(names[agent]))
/** Everything that a reader was told, in the page and in the window. */
const told = () => [...document.querySelectorAll('[role="status"], [role="alert"]')].map(({ textContent }) => textContent).join(' ')
/** As the system does when the person comes back from the Terminal. */
const comeBack = () => flushSync(() => { dispatchEvent(new FocusEvent('focus')) })

function openSetup(expect: Expect, chat: ChatState, room = scenes.playing.state) {
  const screen = openChat(chat, room)
  const focused = () => document.activeElement?.outerHTML.slice(0, 120)
  const self = Object.assign(screen, {
    gear: () => button(screen.place, 'Configurações'),
    press(name: string) {
      const found = inside(name)
      if (!found) throw new Error(`There is no button ${name} in the window: ${words()}`)
      focusOn(found)
      flushSync(() => found.click())
    },
    async shows(wanted: string, when: string) {
      // It arrives from nothing, and in the first frame nobody could see or press what is in it.
      await soon(() => title() === wanted && !!inside('Fechar'))
      // In another window, nothing that comes next means anything.
      if (title() !== wanted) throw new Error(`the window: ${when}, it should be “${wanted}”, and it is “${title()}”`)
    },
    async focusIn(name: string, when: string) {
      await soon(() => !!inside(name) && document.activeElement === inside(name))
      expect(!!inside(name) && document.activeElement === inside(name), `${when}, the focus is on ${name}`, focused())
    },
    async isClosed(when: string, focus: () => Element | undefined) {
      await soon(() => !dialog() && document.activeElement === focus())
      expect(!dialog(), `${when}, there is no window`, words())
      expect(document.activeElement === focus(), `${when}, the focus is where the person was`, focused())
    },
    /** Writes and presses Enter, which must do nothing else: the same key would press the button that gets the focus. */
    async ask() {
      await screen.open()
      screen.type(request)
      let goesOn = true
      flushSync(() => { goesOn = press('Enter') })
      expect(!goesOn, 'the Enter that sends does nothing else', 'it goes on')
    },
    keeps(when: string) {
      expect(screen.field.value === request, `${when}, what the person wrote is still there`, screen.field.value)
    },
    asks(wanted: string[], when: string) {
      const kinds = screen.asked().map(({ kind }) => kind).filter(kind => kind !== 'setLayout')
      expect(kinds.join() === wanted.join(), `${when}, the page asks for ${wanted.join() || 'nothing'}`, kinds)
    },
    /** What the app sends during a check, and then what it found. */
    finds(...agents: ChatAgent[]) { screen.show({ agents: agents.map(({ agent }) => checking(agent)), ...rest() }); screen.show({ agents, ...rest() }) },
  })
  /** `show` with agents is a whole situation. */
  const rest = () => { const { agents: _, ...others } = chat; return others }
  return self
}

async function testSettings(expect: Expect) {
  const screen = openSetup(expect, chatWith([ready('claude'), locked], { agent: 'claude' }))
  const buttons = [...screen.place.querySelectorAll('.room-header button')].filter(one => one.checkVisibility())
  expect(!!screen.gear() && buttons.at(-1) === screen.gear(), 'Configurações is the last button of the header', buttons.map(one => (one as HTMLElement).ariaLabel))
  if (!screen.gear()) return screen.close()

  focusOn(screen.gear()!)
  flushSync(() => screen.gear()!.click())
  await screen.shows('Configurações', 'after the gear')
  // With nothing to solve, the first useful button is the one that checks.
  await screen.focusIn('Verificar de novo', 'with an AI ready')
  expect(/Pronto/.test(row('claude')?.innerText ?? ''), 'Claude Code is ready', words())
  expect(/Ainda não liberado no deejAi/.test(row('codex')?.innerText ?? '') && !row('codex')!.querySelector('button'),
    'Codex says that it is not released, without a button', row('codex')?.outerHTML)
  expect(!/Aplicar direto|Aprovar antes|sugest|modelo/i.test(words()), 'what belongs to the chat and to the queue is not here', words())
  screen.key(' ')
  screen.key('z')
  expect(!screen.played().length, 'no key in the window reaches the Sala', 'one does')
  screen.key('Escape')
  await screen.isClosed('after Esc', screen.gear)
  flushSync(() => screen.gear()!.click())
  await screen.shows('Configurações', 'after the gear again')
  screen.press('Fechar')
  await screen.isClosed('after the X', screen.gear)
  screen.asks([], 'only looking')

  // Every cause of bridge/errors.ts that an agent can have, by its code.
  flushSync(() => screen.gear()!.click())
  await screen.shows('Configurações', 'after the gear, for each cause')
  for (const [code, state, action] of [
    ['agent_not_installed', 'Não instalado', 'Instalar'], ['not_logged_in', 'Falta entrar na conta', 'Entrar'],
    ['agent_outdated', 'Versão antiga', 'Resolver'], ['agent_not_responding', 'Não respondeu', 'Resolver'],
    ['windows_cmd_unsupported', '', 'Resolver'], ['windows_shell_missing', '', 'Resolver'],
    ['account_blocked', '', 'Resolver'], ['agent_error', '', 'Resolver'],
  ] as const) {
    screen.show(chatWith([without('claude', code), locked]))
    const found = row('claude'), offered = [...found?.querySelectorAll('button') ?? []]
    expect(!!found?.innerText.includes(state) && offered.length === 1 && button(found, action) === offered[0],
      `with ${code}, Claude Code says “${state}” and offers ${action}`, found?.innerText)
    // Only an agent that is slow to answer did not answer.
    if (!state) expect(!/Não respondeu|Não instalado|Versão antiga|Falta entrar/.test(found?.innerText ?? ''), `${code} is not told as another cause`, found?.innerText)
  }

  screen.show(chatWith([without('claude', 'agent_not_installed'), locked]))
  screen.press('Verificar de novo')
  screen.asks(['checkAgents'], 'checking by hand')
  screen.show(chatWith([checking('claude'), checking('codex')]))
  expect(/Verificando…/.test(row('claude')?.innerText ?? ''), 'during the check, the AI says so', words())
  screen.press('Verificar de novo')
  screen.asks([], 'in the middle of a check')
  screen.show(chatWith([without('claude', 'not_logged_in'), locked]))
  await screen.focusIn('Verificar de novo', 'after the check')

  // One level at a time, with the focus where it was.
  screen.press('Entrar')
  await screen.shows('Entrar no Claude Code', 'from the settings')
  screen.key('Escape')
  await screen.shows('Configurações', 'after Esc in the guide')
  screen.press('Entrar')
  await screen.shows('Entrar no Claude Code', 'from the settings again')
  screen.press('Voltar')
  await screen.shows('Configurações', 'after Voltar')
  screen.key('Escape')
  await screen.isClosed('after the second Esc', screen.gear)
  screen.close()

  // The gear does not depend on the chat, nor on songs.
  const failed = openSetup(expect, { ...chatScenes.notOpened.chat }, scenes.empty.state)
  flushSync(() => failed.gear()?.click())
  await failed.shows('Configurações', 'when the chat did not open')
  expect(words().includes('O chat não abriu') && !inside('Verificar de novo'), 'the window says why, and offers nothing that would not work', words())
  failed.close()
}

/** From a request without any AI to the first conversation, without starting the app again. */
async function testGuide(expect: Expect) {
  const screen = openSetup(expect, chatWith([without('claude', 'agent_not_installed'), locked]))
  await screen.open()
  expect(!dialog() && screen.chat.innerText.includes('Conecte uma IA para conversar.') && !!button(screen.chat, 'Conectar'),
    'opening the chat opens no window, only an invitation', screen.chat.innerText)
  screen.use('Conectar')
  await screen.shows('Instalar o Claude Code', 'after Conectar, with one AI released')
  screen.key('Escape')
  await screen.isClosed('after Esc', () => screen.field)

  await screen.ask()
  await screen.shows('Instalar o Claude Code', 'after a request')
  await screen.focusIn('Copiar', 'in the first step')
  screen.asks([], 'without an AI')
  screen.keeps('with the guide open')
  // Holding Enter goes on pressing, and now the focus is on a button.
  const held = new KeyboardEvent('keydown', { key: 'Enter', repeat: true, bubbles: true, cancelable: true })
  document.activeElement!.dispatchEvent(held)
  expect(held.defaultPrevented, 'the Enter of the request, still held, presses nothing in the window', 'it does')
  const { left, top, right, bottom } = box(dialog()!), check = box(inside('Verificar de novo')!)
  expect(left >= 0 && top >= 0 && right <= innerWidth && bottom <= innerHeight, 'the window fits in the app', [left, top, right, bottom, innerWidth, innerHeight])
  expect(check.top >= top && check.bottom <= bottom && dialog()!.scrollWidth <= dialog()!.clientWidth, 'the main button is in sight and nothing is cut at the side',
    [check.top, check.bottom, dialog()!.scrollWidth, dialog()!.clientWidth])
  screen.key('Escape')
  await screen.isClosed('after giving up', () => screen.field)
  screen.keeps('after giving up')
  flushSync(() => { press('Enter') })
  await screen.shows('Instalar o Claude Code', 'after another Enter')

  // By hand, when the Terminal has not finished.
  screen.press('Verificar de novo')
  screen.asks(['checkAgents'], 'checking by hand')
  screen.show(chatWith([checking('claude'), checking('codex')]))
  expect(title() === 'Instalar o Claude Code' && codes().includes(commands.claude.windows.install) && !!inside('Verificando…'),
    'during the check, the step stays on the screen', words())
  screen.press('Verificando…')
  comeBack()
  screen.asks([], 'in the middle of a check')
  // The person may have gone back to the command before the check finished.
  focusOn(inside('Copiar')!)
  screen.show(chatWith([without('claude', 'agent_not_installed'), locked]))
  const notFound = 'Não encontramos o Claude Code.'
  await soon(() => words().includes(notFound) && told().includes(notFound))
  expect(words().includes(notFound) && told().includes(notFound), 'the step says that it did not find it, also to a reader', [words(), told()])
  await screen.focusIn('Verificar de novo', 'after not finding it')

  // By itself, when the person comes back.
  comeBack()
  screen.asks(['checkAgents'], 'coming back from the Terminal')
  screen.finds(without('claude', 'not_logged_in'), locked)
  await screen.shows('Entrar no Claude Code', 'once installed')
  await screen.focusIn('Copiar', 'in the second step')
  expect(!words().includes(notFound) && words().includes('O deejAi nunca vê a sua senha.') && !dialog()!.querySelector('input'),
    'the step of the account asks for no password', words())

  const before = told()
  focusOn(inside('Fechar')!)
  comeBack()
  screen.asks(['checkAgents'], 'coming back too soon')
  screen.finds(without('claude', 'not_logged_in'), locked)
  await frames(3)
  expect(title() === 'Entrar no Claude Code' && !/Ainda falta/.test(words()) && told() === before && document.activeElement === inside('Fechar'),
    'when nothing changed by itself, nothing is said and the focus stays', [words(), told()])
  screen.press('Verificar de novo')
  screen.finds(without('claude', 'not_logged_in'), locked)
  await soon(() => /Ainda falta entrar na conta/.test(words()))
  expect(/Ainda falta entrar na conta/.test(words()), 'by hand, the step says that the account is missing', words())
  screen.asked()

  comeBack()
  screen.finds(ready('claude'), locked)
  await soon(() => /Tudo pronto/.test(words()))
  expect(/Tudo pronto/.test(words()), 'then everything is ready', words())
  await screen.focusIn('Conversar com o Claude Code', 'at the end')
  screen.asked()
  comeBack()
  screen.asks([], 'when everything is ready')
  screen.press('Conversar com o Claude Code')
  screen.asks(['chooseAgent'], 'at the end of the guide')
  screen.show(chatWith([ready('claude'), locked], { agent: 'claude' }))
  await screen.isClosed('after the guide', () => screen.field)
  screen.keeps('after the guide')
  await frames(3)
  screen.asks([], 'until the person presses Enter')
  screen.key('Enter')
  screen.asks(['send'], 'with Enter')
  comeBack()
  screen.asks([], 'without the guide')
  expect(!screen.played().length, 'the music goes on as it was', 'something changed it')
  screen.close()
}

/** The app may not know yet, and there may be a choice. */
async function testGuideOpens(expect: Expect) {
  const unknown = [checking('claude'), checking('codex')]
  for (const found of [ready('claude'), without('claude', 'not_logged_in')]) {
    const screen = openSetup(expect, chatWith(unknown, { agent: 'claude' }))
    await screen.ask()
    expect(!dialog() && screen.chat.innerText.includes('Verificando…'), 'while the app checks, the chat says so and no window opens', screen.chat.innerText)
    screen.show(chatWith([found, locked], { agent: 'claude' }))
    if (found.ready) {
      await frames(3)
      expect(!dialog(), 'with the AI ready, no window opens', words())
      screen.asks([], 'when the check ends')
      screen.keeps('when the check ends')
      screen.key('Enter')
      screen.asks(['send'], 'with another Enter')
    } else {
      await screen.shows('Entrar no Claude Code', 'when something is missing after all')
      screen.keeps('with the guide open')
    }
    screen.close()
  }
  // Who closed the chat is doing something else.
  const gone = openSetup(expect, chatWith(unknown, { agent: 'claude' }))
  await gone.ask()
  gone.key('Escape')
  gone.show(chatWith([without('claude', 'agent_not_installed'), locked], { agent: 'claude' }))
  await frames(3)
  expect(!dialog(), 'no window opens after the chat was closed', words())
  gone.close()

  const both = [without('claude', 'agent_not_installed'), without('codex', 'not_logged_in')]
  const choice = openSetup(expect, chatWith(both))
  await choice.ask()
  await choice.shows('Qual IA você quer usar?', 'with two AIs and none chosen')
  await choice.focusIn('Claude Code', 'in the choice')
  choice.press('Codex')
  await choice.shows('Entrar no Codex', 'after choosing Codex')
  choice.key('Escape')
  await choice.shows('Qual IA você quer usar?', 'after Esc')
  choice.key('Escape')
  await choice.isClosed('after another Esc', () => choice.field)
  choice.keeps('after giving up the choice')
  choice.close()

  for (const [agents, agent, wanted] of [
    [both, 'codex', 'Entrar no Codex'],
    // It was chosen before the app locked it, and installing it would solve nothing.
    [[without('claude', 'agent_not_installed'), locked], 'codex', 'Instalar o Claude Code'],
  ] as const) {
    const screen = openSetup(expect, chatWith([...agents], { agent }))
    await screen.ask()
    await screen.shows(wanted, `with ${agent} chosen and ${agents[1].problem?.code}`)
    screen.close()
  }

  // The account can be lost in the middle of a conversation. The window waits for the person.
  const [turn] = chatScenes.offline.chat.turns
  const lost = (code: ChatProblemCode) => ({ ...turn, problem: { ...turn.problem!, text: lie, code } })
  const talk = openSetup(expect, chatWith([ready('claude'), locked], { agent: 'claude' }))
  await talk.open()
  for (const code of ['usage_limit_reached', 'no_connection', 'account_blocked'] as const) {
    talk.show({ turns: [lost(code)] })
    expect(!button(talk.chat, 'Entrar'), `${code} is not solved by the account`, talk.chat.innerText)
  }
  talk.show(chatWith([without('claude', 'not_logged_in'), locked], { agent: 'claude', turns: [lost('not_logged_in')] }))
  await frames(3)
  expect(!dialog() && !!button(talk.chat, 'Entrar'), 'when the account is lost, the request offers Entrar and no window opens', [words(), talk.chat.innerText])
  if (button(talk.chat, 'Entrar')) {
    talk.use('Entrar')
    await talk.shows('Entrar no Claude Code', 'after Entrar')
  }
  talk.close()
}

/** What each step says, for each AI and each system. */
async function testGuideSteps(expect: Expect) {
  for (const agent of ['claude', 'codex'] as const) for (const system of ['windows', 'linux'] as const) {
    const { login, update, success, [system]: own } = commands[agent], name = names[agent], where = `${name} on ${system}`
    const only = (code: ChatProblemCode) => agent === 'claude' ? [without('claude', code), locked] : [without('claude', 'agent_not_installed'), without('codex', code)]
    const screen = openSetup(expect, chatWith(only('agent_not_installed'), { agent, system }))
    await screen.ask()
    const has = (what: string[], when: string) => expect(what.every(one => words().includes(one)), `${where}, ${when}: ${what.join(' + ')}`, words())
    const shows = (wanted: string[], when: string) => expect(codes().join('\n') === wanted.join('\n'), `${where}, ${when}: only the commands of this system`, codes())
    const reveal = () => { for (const more of dialog()?.querySelectorAll('details') ?? []) more.open = true }
    const terminal = system === 'windows' ? ['powershell', 'Enter'] : ['Ctrl', 'Alt', 'T']
    await screen.shows('Instalar o ' + name, where)
    shows([own.install], 'installing')
    has(['Abra o Terminal', ...terminal, success, ...agent === 'codex' ? ['Start Codex now?', 'responda N'] : []], 'installing')
    reveal()
    const link = dialog()?.querySelector<HTMLAnchorElement>('a[href]')
    expect(link?.href === help[agent] && link.target === '_blank' && /noreferrer|noopener/.test(link.rel), `${where}: the official help opens outside of the app`, link?.outerHTML)

    comeBack()
    screen.finds(...only('not_logged_in'))
    await screen.shows('Entrar no ' + name, where)
    reveal()
    shows([login, own.path], 'entering')
    has(['Abra um Terminal novo', ...terminal], 'entering')
    screen.close()

    const old = openSetup(expect, chatWith(only('agent_outdated'), { agent, system }))
    await old.ask()
    await old.shows('Atualizar o ' + name, where)
    await old.focusIn('Copiar', 'with an old version')
    shows([update], 'updating')
    old.close()
  }
  for (const code of ['agent_not_responding', 'windows_cmd_unsupported', 'windows_shell_missing', 'account_blocked', 'agent_error'] as const) {
    const screen = openSetup(expect, chatWith([without('claude', code), locked]))
    await screen.ask()
    await screen.shows('Claude Code', 'with ' + code)
    await screen.focusIn('Verificar de novo', 'with ' + code)
    expect(words().includes(lie) && words().includes(hint) && !codes().length, `${code} shows what the bridge says, and no command`, words())
    screen.close()
  }
}

/** The list can show another AI without changing the one in use. Only the code tells what to offer. */
async function testModelGuide(expect: Expect) {
  const screen = openSetup(expect, chatWith([without('claude', 'agent_not_installed'), locked]))
  await screen.open()
  screen.type(request)
  try {
    screen.use('Escolher modelo')
    await soon(() => !!inside('Codex'))
    expect(document.activeElement?.ariaLabel === 'Buscar modelo', 'with no AI chosen the list opens in the search', words())
    screen.press('Codex')
    expect(words().includes('Ainda não liberado no deejAi') && !dialog()!.querySelector('button:not([aria-pressed])'),
      'a locked AI offers no action, even when the bridge suggests checking', words())
    screen.key('Escape')
    await soon(() => !dialog())
  } finally { screen.close() }
}

async function testModelSteps(expect: Expect) {
  const screen = openSetup(expect, chatWith([ready('claude'), ready('codex')], { agent: 'codex' }))
  await screen.open()
  screen.type(request)
  try {
    for (const [code, action, wanted] of [
      ['agent_not_installed', 'Instalar', 'Instalar o Claude Code'], ['not_logged_in', 'Entrar', 'Entrar no Claude Code'],
      ['agent_outdated', 'Resolver', 'Atualizar o Claude Code'], ['agent_not_responding', 'Resolver', 'Claude Code'],
    ] as const) {
      screen.show(chatWith([without('claude', code), ready('codex')], { agent: 'codex' }))
      screen.use('Modelo:')
      await soon(() => !!inside('Claude Code'))
      screen.press('Claude Code')
      screen.press(action)
      await screen.shows(wanted, 'from the list with ' + code)
      await screen.focusIn(code === 'agent_not_responding' ? 'Verificar de novo' : 'Copiar', 'after the list closes')
      screen.key('Escape')
      await screen.isClosed('after leaving the guide', () => screen.field)
      screen.keeps('after looking at another AI')
      screen.asks([], 'without choosing a new AI')
    }
  } finally { screen.close() }
}

/** The command goes to the clipboard and nowhere else. */
async function testCopy(expect: Expect) {
  const real = document.execCommand, copied: string[] = []
  let accepts = true
  const clipboard = (writeText?: (text: string) => Promise<void>) =>
    Object.defineProperty(navigator, 'clipboard', { configurable: true, value: writeText && { writeText } })
  // As the browser does: what is selected is what is copied.
  document.execCommand = name => {
    const field = document.activeElement
    if (name === 'copy' && accepts) copied.push(field instanceof HTMLTextAreaElement ? field.value : getSelection()!.toString())
    return accepts
  }
  try {
    const { install } = commands.claude.windows
    for (const [how, write] of [
      ['with the clipboard of the page', async (text: string) => { copied.push(text) }],
      ['when the page may not use it', async () => { throw new DOMException('no', 'NotAllowedError') }],
      ['where the page has none', undefined],
    ] as const) {
      clipboard(write)
      const screen = openSetup(expect, chatWith([without('claude', 'agent_not_installed'), locked]))
      await screen.ask()
      await screen.shows('Instalar o Claude Code', how)
      await screen.focusIn('Copiar', how)
      copied.length = 0
      screen.press('Copiar')
      await soon(() => !!inside('Copiado'))
      expect(copied.join('\n') === install, `${how}, the whole command is copied once`, copied)
      expect(!!inside('Copiado') && told().includes('Comando copiado.'), `${how}, the person knows it`, [words(), told()])
      expect(document.activeElement === inside('Copiado'), `${how}, the focus stays`, document.activeElement?.outerHTML.slice(0, 120))
      screen.asks([], 'copying')
      screen.close()
    }
    accepts = false
    const screen = openSetup(expect, chatWith([without('claude', 'agent_not_installed'), locked]))
    await screen.ask()
    await screen.focusIn('Copiar', 'when nothing copies')
    screen.press('Copiar')
    await soon(() => /Não deu para copiar/.test(words()))
    expect(/Não deu para copiar/.test(words()) && !inside('Copiado'), 'when it was not copied, the window does not say that it was', words())
    screen.close()
  } finally {
    document.execCommand = real
    // The one of the browser is under this one.
    delete (navigator as { clipboard?: unknown }).clipboard
  }
}

export const testSetup = {
  settings: testSettings, guide: testGuide, guideOpens: testGuideOpens, guideSteps: testGuideSteps, modelGuide: testModelGuide, modelSteps: testModelSteps, copy: testCopy,
}
