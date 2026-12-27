// The choice of model and effort (#463, RF-10, RF-11) in a real page: the keys, the focus and what fits. Part of
// testScreen.tsx, with the false engine of testChat.tsx, so after each choice the test says what the app answers.
import { flushSync } from 'react-dom'
import { chatScenes } from '../chat/scenes'
import type { ChatState } from '../chat/state'
import type { ChatEffort, ChatOperation } from '../contract.generated'
import { button, frames, pass, soon, type Expect } from './openRoom'
import { openChat } from './testChat'
import { focusOn } from './testScreen'

const { models, modelChosen, modelsMissing, modelsLocked, modelGone, modelRefused, limit } = chatScenes
const under = 'Mais esforço pensa melhor, demora mais e gasta mais da sua cota.'
const starts = 'Trocar de agente começa uma conversa nova.'
const json = JSON.stringify

async function open(chat: ChatState) {
  const screen = openChat(chat)
  await screen.open()
  const list = () => document.querySelector<HTMLElement>('[role="dialog"][aria-label="Modelo e esforço"]')
  const all = (selector: string) => [...list()?.querySelectorAll<HTMLElement>(selector) ?? []]
  const words = (element?: Element | null) => (element?.textContent ?? '').replace(/\s+/g, ' ').trim()
  return Object.assign(screen, {
    list, all, words,
    opener2: () => screen.chat.querySelector<HTMLElement>('button[aria-haspopup="dialog"]')!,
    search: () => list()!.querySelector('input')!,
    rows: () => all('[role="option"]'),
    row: (name: string) => all('[role="option"]').find(row => words(row).startsWith(name)),
    efforts: () => all('[role="radio"]').map(words),
    checked: (role: 'option' | 'radio') => all(`[role="${role}"]:is([aria-selected="true"], [aria-checked="true"])`).map(words),
    /** The row that Enter would choose. */
    active: () => words(document.getElementById(document.activeElement?.getAttribute('aria-activedescendant') ?? '')),
    focus: () => { const at = document.activeElement; return at?.ariaLabel ?? words(at) },
    async openList(name?: string) {
      const from = name ? button(screen.chat, name) : screen.chat.querySelector<HTMLElement>('button[aria-haspopup="dialog"]')
      if (!from) throw new Error(`There is no button ${name ?? 'of the model'} in: ${screen.chat.innerText}`)
      focusOn(from)
      flushSync(() => from.click())
      await soon(() => !!list()?.contains(document.activeElement))
      if (!list()) throw new Error('The list of models did not open')
    },
    /** As the browser does with each letter. */
    find(text: string) {
      const field = list()!.querySelector('input')!
      field.focus()
      field.setRangeText(text, 0, field.value.length, 'end')
      flushSync(() => field.dispatchEvent(new InputEvent('input', { bubbles: true, data: text, inputType: 'insertText' })))
    },
    click(element: HTMLElement | undefined, what: string) {
      if (!element) throw new Error(`There is no ${what} in: ${list()?.innerText}`)
      flushSync(() => element.click())
    },
    /** What the app would answer to a choice of Claude. */
    chose(id?: string, effort?: ChatEffort) {
      const [claude, codex] = models.chat.agents, model = claude.models!.find(model => model.id === id)
      screen.show({ agents: [{ ...claude, model: model && { id: model.id, name: model.name }, effort }, codex], agent: 'claude', askFirst: false, turns: models.chat.turns })
    },
  })
}
type Screen = Awaited<ReturnType<typeof open>>

function asks(screen: Screen, expect: Expect, wanted: ChatOperation[], when: string) {
  const asked = screen.asked()
  // The order of the fields does not matter, and one that is absent is the default.
  const plain = (all: ChatOperation[]) => json(all.map(one => Object.entries(one).filter(([, value]) => value !== undefined).sort()))
  expect(plain(asked) === plain(wanted), `${when}, the chat asks for ${json(wanted)}`, asked)
}

/** The whole way with the keys: open, choose a model and an effort, leave and send. */
async function testKeys(expect: Expect) {
  const screen = await open(models.chat)
  screen.type('Sobe a próxima')
  await screen.openList()
  expect(document.activeElement === screen.search() && screen.search().role === 'combobox', 'the list opens in the search', document.activeElement?.outerHTML)
  const names = screen.rows().map(screen.words)
  expect(names.length === 4 && ['Opus 5.6', 'Sonnet 5.6', 'Haiku 5.5', 'Mostrar antigos'].every((name, i) => names[i].startsWith(name)),
    'it has the models of now, in the order of the program, and the old ones behind a row', names)
  expect(names[0].includes('Padrão') && names.filter(name => name.includes('Padrão')).length === 1, 'only the usual one is marked', names)
  expect(screen.active().startsWith('Opus 5.6') && screen.checked('option').length === 1, 'it starts at the model in use', screen.active())
  expect(json(screen.efforts()) === json(['Baixo', 'Médio', 'Alto', 'Muito alto', 'Máximo']) && !screen.checked('radio').length,
    'it has the efforts, and none is marked while nobody chose', [screen.efforts(), screen.checked('radio')])
  expect(screen.list()!.innerText.includes(under), 'it says what the effort costs', screen.list()!.innerText)

  screen.key('ArrowUp')
  expect(screen.active() === 'Mostrar antigos', 'the arrows go around', screen.active())
  screen.key('ArrowDown')
  screen.key('ArrowDown')
  screen.key('Enter')
  asks(screen, expect, [{ kind: 'chooseModel', agent: 'claude', model: 'sonnet' }], 'Enter on Sonnet')
  screen.chose('sonnet')
  await soon(() => document.activeElement?.role === 'radio')
  expect(document.activeElement?.role === 'radio' && json(screen.efforts()) === json(['Baixo', 'Médio', 'Alto']),
    'the list stays open and the focus goes to the efforts of the new model', [screen.focus(), screen.efforts()])
  await soon(() => /Sonnet 5\.6/.test(screen.said))
  expect(/Sonnet 5\.6/.test(screen.said), 'a reader hears the new model', screen.said)
  screen.key(' ')
  asks(screen, expect, [{ kind: 'chooseModel', agent: 'claude', model: 'sonnet', effort: 'low' }], 'Space on the first effort')
  screen.chose('sonnet', 'low')
  screen.key('ArrowDown')
  asks(screen, expect, [{ kind: 'chooseModel', agent: 'claude', model: 'sonnet', effort: 'medium' }], 'the down arrow in the efforts')
  screen.chose('sonnet', 'medium')
  expect(json(screen.checked('radio')) === json(['Médio']) && screen.focus() === 'Médio', 'the effort is marked and has the focus', screen.focus())
  // The way back to the default of the model.
  const again = 'Escolher de novo volta ao padrão'
  const told = document.getElementById(document.activeElement?.getAttribute('aria-describedby')?.split(' ')[0] ?? '')
  expect(told?.textContent === again, 'a reader hears how to go back to the default', document.activeElement?.outerHTML)
  expect(!screen.all('[role="radio"][aria-checked="false"][aria-describedby]').length, 'only of the marked effort', screen.list()!.innerHTML)
  screen.key(' ')
  asks(screen, expect, [{ kind: 'chooseModel', agent: 'claude', model: 'sonnet' }], 'choosing the marked effort again')
  screen.chose('sonnet', 'medium')

  screen.key('ArrowLeft')
  expect(document.activeElement === screen.search(), 'the left arrow goes from the efforts to the search', screen.focus())
  screen.key('ArrowRight')
  expect(screen.focus() === 'Médio', 'the right arrow goes to the effort in use', screen.focus())
  screen.key('ArrowLeft')
  screen.key('ArrowLeft')
  expect(screen.focus() === 'Claude Code', 'the left arrow goes from the empty search to the agents', screen.focus())
  const around: string[] = []
  for (let i = 0; i < 3; ++i) { screen.key('Tab'); around.push(screen.focus()) }
  expect(json(around) === json(['Buscar modelo', 'Médio', 'Claude Code']), 'Tab goes around the three parts', around)

  screen.key('Escape')
  await soon(() => !screen.list() && document.activeElement === screen.opener2())
  expect(!screen.list() && screen.isOpen && document.activeElement === screen.opener2(), 'Esc closes only the list, and its button has the focus', screen.focus())
  expect(screen.opener2().ariaLabel === 'Modelo: Sonnet 5.6, esforço médio', 'the button tells the choice', screen.opener2().ariaLabel)
  expect(!screen.played().length, 'none of these keys reaches the Sala', 'one does')
  focusOn(screen.field)
  screen.key('Enter')
  asks(screen, expect, [{ kind: 'send', request: [{ kind: 'text', text: 'Sobe a próxima' }] }], 'after choosing, Enter in the field')
  screen.close()
}

async function testList(expect: Expect) {
  const screen = await open(modelChosen.chat)
  await screen.openList()
  screen.click(screen.row('Mostrar antigos'), 'row of the old ones')
  expect(!!screen.row('Opus 5.5') && !!screen.row('Haiku 4.5') && !!screen.row('Mostrar menos') && !screen.asked().length,
    'the old models come when the person asks', screen.list()!.innerText)
  screen.click(screen.row('Haiku 4.5'), 'old model')
  asks(screen, expect, [{ kind: 'chooseModel', agent: 'claude', model: 'haiku-old' }], 'an old model')
  screen.chose('haiku-old')
  expect(!screen.efforts().length && screen.list()!.innerText.includes('Este modelo não tem níveis.'), 'a model without levels says so', screen.list()!.innerText)
  expect(!!screen.list()!.contains(document.activeElement), 'and the focus stays in the list', screen.focus())
  screen.click(screen.row('Opus 5.6'), 'usual model')
  // Without an id, it goes on being the default when the program changes it.
  asks(screen, expect, [{ kind: 'chooseModel', agent: 'claude' }], 'the default')
  screen.key('Escape')
  await soon(() => !screen.list())

  await screen.openList()
  expect(!screen.row('Opus 5.5') && !!screen.row('Haiku 4.5'), 'opened again, the only old one is the one in use', screen.list()!.innerText)
  screen.find('óPUS')
  expect(screen.rows().length === 2 && !!screen.row('Opus 5.5') && screen.active().startsWith('Opus 5.6'), 'the search finds the old ones too, without accents or capitals', screen.rows().map(screen.words))
  screen.find('codex')
  expect(screen.rows().length === 2 && !!screen.row('GPT-6.1 Sol'), 'and the ones of the other agent, by its name', screen.rows().map(screen.words))
  screen.find('zzz')
  expect(!screen.rows().length && screen.list()!.innerText.includes('Nenhum modelo encontrado.'), 'it says when there is none', screen.list()!.innerText)
  screen.key('Enter')
  screen.key(' ')
  expect(!screen.asked().length && !screen.played().length, 'then Enter and Space do nothing', 'they do')

  screen.find('')
  screen.refuse(true)
  screen.click(screen.row('Sonnet 5.6'), 'model')
  screen.asked()
  const why = 'Este modelo não está disponível agora. Escolha outro da lista.'
  screen.show({ refusal: why })
  await soon(() => !!screen.list()?.innerText.includes(why))
  expect(!!screen.list()?.innerText.includes(why), 'a choice that the app refuses says why in the list', screen.list()?.innerText)
  screen.refuse(false)
  // As the mouse does outside of it.
  for (const type of ['pointerdown', 'mousedown', 'pointerup', 'mouseup', 'click'])
    screen.field.dispatchEvent(new (type.startsWith('pointer') ? PointerEvent : MouseEvent)(type, { bubbles: true, cancelable: true, button: 0 }))
  await soon(() => !screen.list())
  expect(!screen.list() && screen.isOpen, 'a click outside closes only the list', 'it does not')
  screen.close()
}

async function testAgents(expect: Expect) {
  const screen = await open(models.chat)
  await screen.openList()
  screen.key('ArrowLeft')
  screen.key('ArrowDown')
  await soon(() => !!screen.row('GPT-6.1 Sol'))
  expect(screen.focus() === 'Codex' && !!screen.row('GPT-6.1 Sol') && !screen.row('Opus 5.6'), 'the arrows in the agents show the models of the other one', screen.list()!.innerText)
  expect(!screen.asked().length && screen.list()!.innerText.includes(starts) && !screen.efforts().length,
    'nothing changes yet, and the list says that another agent starts a new conversation', screen.list()!.innerText)
  screen.key('ArrowRight')
  screen.key('Enter')
  asks(screen, expect, [{ kind: 'chooseModel', agent: 'codex' }], 'the default of the other agent')
  screen.show({ ...models.chat, agent: 'codex', turns: [] })
  await soon(() => screen.efforts().length === 3)
  expect(screen.efforts().length === 3 && !screen.list()!.innerText.includes(starts), 'then it is the one in use, with its efforts', screen.list()!.innerText)
  screen.key('Escape')
  await soon(() => !screen.list())

  screen.show(modelsLocked.chat)
  await screen.openList()
  screen.click(screen.all('button').find(({ ariaLabel }) => ariaLabel?.startsWith('Codex')), 'agent that is not ready')
  expect(!screen.rows().length && screen.list()!.innerText.includes('O Codex não está conectado à sua conta.'), 'an agent that is not ready says why, instead of models', screen.list()!.innerText)
  screen.click(screen.all('button').find(({ innerText }) => innerText.trim() === 'Verificar de novo'), 'button to check again')
  asks(screen, expect, [{ kind: 'checkAgents' }], 'the way out of it')
  screen.key('Escape')
  await soon(() => !screen.list())

  // The program did not tell its models, or not yet.
  screen.show(modelsMissing.chat)
  await screen.openList()
  expect(screen.rows().length === 1 && !!screen.row('Modelo padrão') && !screen.efforts().length, 'without the list there is only the default', screen.list()!.innerText)
  screen.key('Escape')
  await soon(() => !screen.list())
  focusOn(screen.field)
  screen.type('Oi')
  screen.key('Enter')
  asks(screen, expect, [{ kind: 'send', request: [{ kind: 'text', text: 'Oi' }] }], 'and the conversation goes on: Enter')

  // The buttons of a request that failed.
  screen.show(modelRefused.chat)
  await screen.openList('Trocar de modelo')
  expect(document.activeElement === screen.search() && screen.active().startsWith('Sonnet 5.6'), 'Trocar de modelo opens the list at the model in use', screen.active())
  screen.key('Escape')
  await soon(() => !screen.list())
  screen.show({ ...limit.chat, agents: models.chat.agents })
  await screen.openList('Trocar de agente')
  expect(!!screen.row('GPT-6.1 Sol') && screen.list()!.innerText.includes(starts), 'Trocar de agente opens it at the other agent', screen.list()!.innerText)
  screen.close()
}

async function testGone(expect: Expect) {
  const screen = await open(modelGone.chat)
  screen.type('Sobe a próxima')
  screen.key('Enter')
  expect(!screen.asked().length && screen.field.value === 'Sobe a próxima', 'with a model that is gone nothing is sent, and the text stays', screen.field.value)
  await soon(() => /Opus 4/.test(screen.said))
  expect(/Opus 4 não está mais disponível/.test(screen.said), 'a reader hears why', screen.said)
  await screen.openList('Trocar de modelo')
  expect(!screen.checked('option').length && !screen.efforts().length, 'no model takes its place by itself', screen.list()!.innerText)
  screen.click(screen.row('Opus 5.6'), 'usual model')
  asks(screen, expect, [{ kind: 'chooseModel', agent: 'claude' }], 'going back to the default')
  screen.show(models.chat)
  screen.key('Escape')
  await soon(() => !screen.list())
  focusOn(screen.field)
  screen.key('Enter')
  asks(screen, expect, [{ kind: 'send', request: [{ kind: 'text', text: 'Sobe a próxima' }] }], 'then the same text goes with Enter')
  screen.close()
}

/** The same in a window behind the others, where the focus moves without telling the page. */
async function testGoneBehind(expect: Expect) {
  const types = ['focus', 'blur', 'focusin', 'focusout'], silent = (event: Event) => { if (event.isTrusted) event.stopImmediatePropagation() }
  types.forEach(type => addEventListener(type, silent, true))
  Object.defineProperty(document, 'hasFocus', { configurable: true, value: () => false })
  try { await testGone(expect) } finally {
    types.forEach(type => removeEventListener(type, silent, true))
    delete (document as { hasFocus?: unknown }).hasFocus
  }
}

async function testFits(expect: Expect) {
  const long = 'Um modelo com um nome bem comprido '.repeat(3)
  const [claude, codex] = modelChosen.chat.agents
  const chat: ChatState = { ...modelChosen.chat, agents: [{ ...claude, models: [...claude.models!, { ...claude.models![1], id: 'long', name: long }], model: { id: 'long', name: long } }, codex] }
  for (const place of ['bottom', 'side'] as const) {
    const screen = await open({ ...chat, layout: { place } })
    const { left, right } = screen.chat.getBoundingClientRect()
    const wide = [...screen.chat.querySelectorAll('*')].filter(one => one.checkVisibility() && (one.getBoundingClientRect().right > right + 1 || one.getBoundingClientRect().left < left - 6))
    expect(!wide.length, `${place}: a long name stays inside the chat`, wide.map(({ outerHTML }) => outerHTML.slice(0, 100)))
    await screen.openList()
    await frames(3)
    const box = screen.list()!.getBoundingClientRect(), opener = screen.opener2().getBoundingClientRect()
    expect(box.left >= 0 && box.top >= 0 && box.right <= innerWidth && box.bottom <= opener.top + 1, `${place}: the list is in the window, over its button`, [box, opener])
    const cut = screen.all('*').filter(one => one.checkVisibility() && one.clientWidth > 1 && one.scrollWidth > one.clientWidth + 1)
    expect(!cut.length, `${place}: nothing in the list scrolls to the side`, cut.map(({ outerHTML }) => outerHTML.slice(0, 100)))
    screen.close()
  }
}

/** With the list already open, as the mouse does: the press closes it and the click opens it for the other agent. */
async function testSwitchOpen(expect: Expect) {
  const screen = await open({ ...limit.chat, agents: models.chat.agents, layout: { place: 'side' } })
  await screen.openList()
  const other = button(screen.chat, 'Trocar de agente')!
  const mouse = (...types: string[]) => types.forEach(type =>
    other.dispatchEvent(new (type.startsWith('pointer') ? PointerEvent : MouseEvent)(type, { bubbles: true, cancelable: true, button: 0 })))
  mouse('pointerdown', 'mousedown')
  focusOn(other)
  // The browser draws between the press and the click.
  await pass(20)
  mouse('pointerup', 'mouseup')
  flushSync(() => other.click())
  await soon(() => !!screen.row('GPT-6.1 Sol'))
  expect(!!screen.row('GPT-6.1 Sol') && !screen.row('Opus 5.6'), 'with the list open, Trocar de agente shows the other agent', screen.list()?.innerText)
  await soon(() => document.activeElement === screen.list()?.querySelector('input'))
  expect(document.activeElement === screen.list()?.querySelector('input'), 'and the search has the focus', screen.focus())
  // As a screen reader presses it, without the mouse.
  flushSync(() => button(screen.chat, 'Modelo: Opus 5.6')!.click())
  await soon(() => !screen.list())
  await screen.openList()
  flushSync(() => other.click())
  await soon(() => !!screen.row('GPT-6.1 Sol') && document.activeElement === screen.search())
  expect(!!screen.row('GPT-6.1 Sol') && document.activeElement === screen.search(), 'the same without the mouse', [screen.focus(), screen.list()?.innerText])
  screen.close()
}

/** A key that is held chooses the model and nothing else. */
async function testHeld(expect: Expect) {
  const screen = await open(models.chat)
  const held = () => flushSync(() => document.activeElement!.dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', repeat: true, bubbles: true, cancelable: true })))
  await screen.openList()
  held()
  expect(document.activeElement === screen.search(), 'the Enter that opened the list, still held, chooses nothing', screen.focus())
  screen.key('ArrowDown')
  screen.key('Enter')
  asks(screen, expect, [{ kind: 'chooseModel', agent: 'claude', model: 'sonnet' }], 'Enter on Sonnet')
  screen.chose('sonnet')
  await soon(() => document.activeElement?.role === 'radio')
  held()
  asks(screen, expect, [], 'Enter still held after choosing the model')
  screen.key('Enter')
  asks(screen, expect, [{ kind: 'chooseModel', agent: 'claude', model: 'sonnet', effort: 'low' }], 'Enter pressed again')
  screen.close()
}

/** Who is faster than the answer of the app chooses for the model that was just chosen, not for the one before. */
async function testQuick(expect: Expect) {
  const screen = await open(modelChosen.chat)
  await screen.openList()
  screen.click(screen.row('Opus 5.6'), 'usual model')
  screen.click(screen.all('[role="radio"]').find(one => screen.words(one) === 'Alto'), 'effort')
  asks(screen, expect, [{ kind: 'chooseModel', agent: 'claude' }, { kind: 'chooseModel', agent: 'claude', effort: 'high' }], 'a model and at once the effort that the last one had')
  screen.click(screen.row('Sonnet 5.6'), 'model in use')
  asks(screen, expect, [{ kind: 'chooseModel', agent: 'claude', model: 'sonnet' }], 'and at once back to the first model')
  screen.click(screen.row('Haiku 5.5'), 'model without levels')
  expect(!screen.efforts().length, 'the efforts are of the model that was just chosen', screen.efforts())
  screen.asked()
  screen.chose('haiku')

  // One that the app refuses leaves nothing behind.
  screen.refuse(true)
  screen.click(screen.row('Sonnet 5.6'), 'model')
  screen.asked()
  await soon(() => !screen.efforts().length)
  expect(!screen.efforts().length, 'after a refusal, the efforts are of the model in use', screen.efforts())
  screen.close()
}

export const testModels = {
  modelKeys: testKeys, modelList: testList, modelAgents: testAgents, modelGone: testGone, modelGoneBehind: testGoneBehind, modelFits: testFits,
  modelSwitchOpen: testSwitchOpen, modelHeld: testHeld, modelQuick: testQuick,
}
