// Acceptance tests of changing a transition in the queue (#29, RF-39, #571, RF-42), from the request to the engine to
// the focus of the keyboard. The engine is false and speaks the contract, so this goes through the same connection as
// the app. Part of testScreen.tsx, for the same real page. What the real engine does is in tests/RoomEditorTests.cpp.
import { flushSync } from 'react-dom'
import { createRoot } from 'react-dom/client'
import type { Transport } from '../commands'
import { LiveRoom } from '../room/LiveRoom'
import { choices, scenes } from '../room/scenes'
import type { RoomState, Transition, TransitionType } from '../room/state'
import { transitions } from '../room/texts'
import { button, motion, open, openIn, pass, soon, withText, type Expect } from './openRoom'
import { focusOn, pointer, press } from './testScreen'

const orderButton = 'Fila espera a edição'
const waitsTip = 'A fila espera você terminar'
const goesOnTip = 'A fila continua se arrumando. Se separar as duas músicas, a edição fecha.'
const tooLate = 'Já não dá tempo para uma troca mais longa.'
const saveButton = 'Salvar transição'
const closeButton = 'Fechar'

type Editor = Omit<NonNullable<RoomState['editor']>, 'suggestion'> & { id: string }
type Status = Pick<RoomState, 'blocked' | 'queue' | 'notices' | 'automaticOrder'> &
  { revision: number, suggestionsOn: boolean, playback?: object, editor?: Editor }
type Asked = { op: string, action?: { kind: string, songId?: string, on?: boolean, transition?: Pick<Transition, 'type' | 'beats'> } }

const [brisa, lume, pulso] = scenes.playing.state.queue

/** Only what the tests need: it opens, closes and applies, and tells the new state in the answer. */
function falseEngine(automaticOrder: boolean) {
  const rate = 48000
  let status: Status = {
    revision: 1, blocked: { undo: 'Nada para desfazer.' }, notices: [], suggestionsOn: true, queue: [brisa, lume, pulso],
    playback: { state: 'paused', song: scenes.playing.state.playback!.song, startSample: 0, endSample: 240 * rate,
      changeSample: 232 * rate, sound: { mediaId: 'm', startSample: 0, sourceOffsetSamples: 0, speed: 1, volume: [[0, 0]] } },
    ...automaticOrder && { automaticOrder },
  }
  let waits = true, opened = 0, refusal: string | undefined
  const listeners = new Set<(text: string) => void>()
  const asked: Asked[] = []
  const change = (next: Partial<Status>) => { status = { ...status, ...next, revision: status.revision + 1 } }

  function obey({ kind, songId, on, transition }: NonNullable<Asked['action']>) {
    const { queue, editor } = status
    if (kind === 'editTransition') {
      const place = queue.findIndex(({ id }) => id === songId)
      change({ editor: { id: 'e' + ++opened, songId: songId!, from: queue[place - 1]?.name ?? 'Maré',
        transition: queue[place].transition!, choices, orderWaits: waits } })
    }
    if (kind === 'cancelTransition') change({ editor: undefined })
    if (kind === 'setOrderWaits') change({ editor: editor && { ...editor, orderWaits: waits = on! } })
    if (kind === 'applyTransition') {
      const { type, beats } = transition!
      const seconds = choices[type].durations.find(duration => duration.beats === beats)?.seconds ?? 0
      change({ editor: undefined, blocked: {},
        queue: queue.map(song => song.id === editor!.songId ? { ...song, transition: { type, beats, seconds } } : song) })
    }
  }
  const transport: Transport = {
    async send(text) {
      const request: Asked = JSON.parse(text)
      const answer = { ok: true, revision: 0, canUndo: false, canRedo: false }
      const fails = (code: string, message: string) => JSON.stringify({ ...answer, ok: false, error: { code, path: 'action', message } })
      if (request.op === 'readTransport')
        return JSON.stringify({ ...answer, transport: { state: 'paused', sample: 144 * rate, sampleRate: rate, output: 'ready' } })
      if (request.op !== 'room' && request.op !== 'readRoom') return fails('Unavailable', '')
      if (request.action) {
        asked.push(request)
        if (refusal) return fails('InvalidTarget', refusal)
        obey(request.action)
      }
      return JSON.stringify({ ...answer, room: status })
    },
    listen(event, receive) {
      if (event !== 'roomChanged') return () => {}
      listeners.add(receive)
      return () => { listeners.delete(receive) }
    },
  }
  return {
    transport,
    get status() { return status },
    tell(next: Partial<Status>) {
      change(next)
      listeners.forEach(receive => receive(JSON.stringify(status)))
    },
    refuse(reason?: string) { refusal = reason },
    asked: () => asked.splice(0).map(({ action }) => action),
  }
}

/** Finds the <select> for `Tipo` or `Duração` inside the editor. */
const selectOf = (inside: Element | null | undefined, name: string) => {
  if (!inside) return null
  const labels = [...inside.querySelectorAll<HTMLLabelElement>('label')]
  const label = labels.find(el => el.firstChild?.textContent?.trim() === name || el.textContent?.startsWith(name))
  const id = label?.htmlFor
  return id ? inside.querySelector<HTMLSelectElement>(`#${CSS.escape(id)}`) : null
}
const optionLabel = (option: HTMLOptionElement) => option.textContent?.trim() ?? ''
const optionsOf = (inside: Element | null | undefined, name: string) =>
  [...(selectOf(inside, name)?.options ?? [])]
const chosenLabel = (inside: Element | null | undefined, name: string) => {
  const select = selectOf(inside, name)
  if (!select || select.disabled || select.selectedIndex < 0) return ''
  return optionLabel(select.options[select.selectedIndex])
}
function setSelectValue(select: HTMLSelectElement, value: string) {
  const setter = Object.getOwnPropertyDescriptor(HTMLSelectElement.prototype, 'value')!.set!
  flushSync(() => {
    setter.call(select, value)
    select.dispatchEvent(new Event('change', { bubbles: true }))
  })
}

/** As the keys do. A window behind the others, as in the CI, gives the focus without telling the page. */
function arrive(at: HTMLElement) {
  focusOn(at)
  if (!document.hasFocus()) at.dispatchEvent(new FocusEvent('focusin', { bubbles: true }))
}

const described = (element?: Element | null) => element ? [element.getAttribute('aria-description'),
  ...(element.getAttribute('aria-describedby') ?? '').split(' ').map(id => id && element.ownerDocument.getElementById(id)?.textContent)].join(' ') : ''

async function start(expect: Expect, { automaticOrder = true } = {}) {
  const engine = falseEngine(automaticOrder)
  const place = document.body.appendChild(document.createElement('div'))
  Object.assign(place.style, { position: 'fixed', inset: '0' })
  const root = createRoot(place)
  flushSync(() => root.render(<LiveRoom transport={engine.transport} />))
  const row = (id: string) => place.querySelector<HTMLElement>(`li[data-song="${id}"]`)
  const change = (id: string) => row(id)?.querySelector<HTMLElement>('[aria-expanded]')
  const editor = () => place.querySelector<HTMLElement>('.editor')
  const field = (name: string) => selectOf(editor(), name)
  await soon(() => !!row(brisa.id))

  async function settle() {
    await pass(30)
    if (!document.hasFocus()) document.activeElement?.dispatchEvent(new FocusEvent('focusin', { bubbles: true }))
  }
  const page = {
    engine, place, row, change, editor, field, settle,
    title: () => editor()?.querySelector('h3')?.textContent,
    options: (name: string) => optionsOf(editor(), name).map(optionLabel).join(', '),
    chosen: (name: string) => chosenLabel(editor(), name),
    spoken: () => place.querySelector('[role="status"]')!.textContent!.trim(),
    notices: () => [...place.querySelectorAll('.notices > *')].map(({ textContent }) => textContent).join(' | '),
    async open(id = brisa.id) {
      const at = change(id)
      if (at) arrive(at)
      at?.click()
      await soon(() => !!editor())
      await settle()
      engine.asked()
      return !!editor()
    },
    async pick(name: string, label: string) {
      const select = field(name)
      const target = optionsOf(editor(), name).find(opt => optionLabel(opt) === label || optionLabel(opt).includes(label))
      if (!select || !target) return expect(false, `the editor has ${label} in ${name}`, page.options(name) || 'no such select')
      arrive(select)
      setSelectValue(select, target.value)
      await settle()
      expect(page.chosen(name) === optionLabel(target), `chooses ${label} in ${name}`, page.chosen(name) || 'nothing')
    },
    async click(name: string) {
      const at = editor() && button(editor()!, name)
      if (!at) return expect(false, `the editor has the button ${name}`, editor()?.innerText ?? 'no editor')
      arrive(at)
      at.click()
      await settle()
    },
    asks(wanted: object[], when: string) {
      const asked = JSON.stringify(engine.asked())
      expect(asked === JSON.stringify(wanted), `${when}, the engine is asked for ${JSON.stringify(wanted)}`, asked)
    },
    focused(wanted: Element | null | undefined, what: string, when: string) {
      const now = document.activeElement
      expect(!!wanted && now === wanted, `${when}, the focus is on ${what}`, now?.outerHTML.slice(0, 120))
    },
    close() { root.unmount(); place.remove() },
  }
  return page
}

const apply = (editorId: string, type: TransitionType, beats: number) =>
  ({ kind: 'applyTransition', editorId, transition: { type, beats } })

export async function testEditor(expect: Expect) {
  motion(false)
  for (const test of [testApplying, testLateness, testLeaving, testSeparation, testOrderButton, testTabOnTheButton,
    testBlockedType, testSameChoice, testAnswering, testDrawing, testSizes]) await test(expect)
  motion()
}

/** The whole way, with the mouse and then with the keys. Type and duration go together, so there is one step to undo. */
async function testApplying(expect: Expect) {
  for (const by of ['the mouse', 'the keys'] as const) {
    const page = await start(expect)
    const at = page.change(brisa.id)
    if (!at) {
      expect(false, 'the row of the song has the button of its transition', page.row(brisa.id)?.innerText ?? 'no row')
      return page.close()
    }
    if (by === 'the mouse') {
      const { left, top, width, height } = at.getBoundingClientRect(), middle = { x: left + width / 2, y: top + height / 2 }
      pointer('pointerdown', middle)
      pointer('pointerup', middle)
    } else {
      focusOn(at)
      at.click()
    }
    await soon(() => !!page.editor())
    await page.settle()
    page.asks([{ kind: 'editTransition', songId: brisa.id }], `opening with ${by}`)
    expect(page.title() === 'Transição · Maré → Brisa', 'the editor says which two songs it is about', page.title() ?? 'no editor')
    if (!page.editor()) return page.close()
    page.focused(page.field('Tipo'), 'Tipo', 'when the editor opens')
    expect(!!button(page.editor()!, saveButton)?.hasAttribute('disabled'), 'Salvar stays disabled until something changes',
      button(page.editor()!, saveButton)?.outerHTML)

    await page.pick('Tipo', 'Subida')
    await page.pick('Duração', '6 s')
    page.asks([], 'before Salvar')
    await page.click(saveButton)
    page.asks([apply('e1', 'fade', 8)], 'Salvar, after changing the type and the duration')
    expect(!page.editor(), 'Salvar closes the editor', page.title())
    expect(page.change(brisa.id)?.innerText === 'Transição · subida · 6 s', 'the row shows what was chosen', page.change(brisa.id)?.innerText)
    page.focused(page.change(brisa.id), 'the transition of the same song', 'after Salvar')

    // A cut has no duration.
    await page.open()
    await page.pick('Tipo', 'Corte seco')
    expect(!!page.field('Duração')?.disabled, 'Corte seco disables duration select', page.options('Duração'))
    await page.click(saveButton)
    page.asks([apply('e2', 'cut', 0)], 'Salvar with Corte seco')
    page.close()
  }
}

/** The music goes on while the person chooses, and what fits gets shorter. */
async function testLateness(expect: Expect) {
  const page = await start(expect)
  if (!await page.open()) {
    expect(false, 'the editor opens', page.notices() || 'no editor')
    return page.close()
  }
  await page.pick('Duração', '8 compassos · 16 s')
  const { editor } = page.engine.status
  const durations = choices.crossfade.durations.slice(0, 2)
  page.engine.tell({ editor: { ...editor!, choices: { ...choices, crossfade: { durations, usual: 16, reason: tooLate } } } })
  await page.settle()
  expect(page.options('Duração') === '2 compassos · 4 s, 4 compassos · 8 s',
    'the durations that no longer fit leave the editor', page.options('Duração'))
  expect(page.chosen('Duração') === '4 compassos · 8 s',
    'the closest one that fits takes the place of the chosen one', page.chosen('Duração'))
  expect(page.editor()!.innerText.includes(tooLate), 'the editor says why', page.editor()!.innerText)

  // It may be late only when the request arrives.
  await page.pick('Tipo', 'Troca de graves')
  page.engine.refuse(tooLate)
  await page.click(saveButton)
  expect(page.notices().includes(tooLate), 'a refusal is said to the person', page.notices())
  expect(page.chosen('Tipo') === 'Troca de graves', 'after a refusal, the editor stays with what was chosen', page.chosen('Tipo') || 'no editor')

  const reason = 'A troca para esta música já vai começar.'
  const [first, ...others] = page.engine.status.queue
  page.engine.refuse()
  page.engine.tell({ queue: [{ ...first, blocked: reason }, ...others] })
  await page.settle()
  page.engine.asked()
  expect(!!button(page.editor()!, saveButton)?.hasAttribute('disabled'), 'Salvar is disabled right before the change',
    button(page.editor()!, saveButton)?.outerHTML)
  await page.click(saveButton)
  page.asks([], 'Salvar right before the change')
  page.close()
}

async function testLeaving(expect: Expect) {
  const page = await start(expect)
  for (const how of ['Esc', closeButton]) {
    if (!await page.open()) {
      expect(false, 'the editor opens', page.notices() || 'no editor')
      break
    }
    await page.pick('Duração', '8 compassos · 16 s')
    expect(page.editor()!.querySelector('.chart')?.getAttribute('data-bars') === '8',
      'changing 16 to 32 beats immediately shifts chart bars to 8', page.editor()!.querySelector('.chart')?.getAttribute('data-bars'))
    if (how === 'Esc') press('Escape')
    else await page.click(closeButton)
    await page.settle()
    page.asks([{ kind: 'cancelTransition' }], how)
    expect(!page.editor() && page.change(brisa.id)?.innerText === 'Transição · suave · 8 s', `${how} leaves the transition as it was`,
      page.change(brisa.id)?.innerText)
    page.focused(page.change(brisa.id), 'the transition of the same song', `after ${how}`)
    await page.open()
    expect(page.chosen('Duração') === '4 compassos · 8 s', `after ${how}, the editor opens again without the old choice`, page.chosen('Duração'))
    press('Escape')
    await page.settle()
    page.engine.asked()
  }
  page.close()
}

/** The engine closes the editor when its songs are no longer one after the other. Nobody is told, and the focus is not lost. */
async function testSeparation(expect: Expect) {
  const page = await start(expect)
  const [first, second, third] = page.engine.status.queue
  const separated = [second, first, third], gone = [second, third]
  for (const [when, queue, wanted] of [
    ['another song came between the two', separated, () => page.change(first.id)],
    ['the song left the queue', gone, () => page.change(second.id)],
  ] as const) {
    page.engine.tell({ queue: [first, second, third] })
    await page.settle()
    if (!await page.open()) {
      expect(false, 'the editor opens', page.notices() || 'no editor')
      break
    }
    await page.pick('Duração', '8 compassos · 16 s')
    const spoken = page.spoken()
    page.engine.tell({ queue: [...queue], editor: undefined })
    await page.settle()
    expect(!page.editor(), `the editor closes when ${when}`, page.title())
    page.focused(wanted(), 'the transition that took its place', `when ${when}`)
    expect(!page.notices() && page.spoken() === spoken, `nothing is said when ${when}`, [page.notices(), page.spoken()])
    page.asks([], `when ${when}`)
  }

  page.engine.tell({ queue: [first, second, third] })
  await page.settle()
  if (await page.open()) {
    const elsewhere = button(page.place, 'Adicionar músicas')!
    focusOn(elsewhere)
    page.engine.tell({ queue: separated, editor: undefined })
    await page.settle()
    page.focused(elsewhere, 'the button where it was', 'when the editor closes with the focus out of it')
  }
  page.close()
}

const box = (element: Element) => element.getBoundingClientRect()
const clear = 'rgba(0, 0, 0, 0)'

async function testOrderButton(expect: Expect) {
  const page = await start(expect)
  const opened = await page.open()
  const toggle = () => page.editor() && button(page.editor()!, orderButton)
  if (!opened || !toggle()) {
    expect(false, `the editor has the button "${orderButton}"`, page.editor()?.innerText ?? 'no editor')
    return page.close()
  }
  const probe = page.editor()!.appendChild(document.createElement('i'))
  probe.style.color = 'var(--action)'
  const action = getComputedStyle(probe).color
  probe.remove()

  const look = () => {
    const at = toggle()!
    const dots = [...at.querySelectorAll('*')].filter(part => !part.closest('svg') && part.checkVisibility())
      .filter(part => box(part).width >= 4 && box(part).width <= 12 && box(part).width === box(part).height)
    return { border: getComputedStyle(at).borderTopColor, dots: dots.map(dot => getComputedStyle(dot).backgroundColor).join() }
  }
  async function shows(waits: boolean, when: string) {
    const at = toggle()
    if (!at) return expect(false, `${when}, the button is there`, page.editor()?.innerText ?? 'no editor')
    expect(at.getAttribute('aria-pressed') === String(waits), `${when}, aria-pressed is ${waits}`, at.getAttribute('aria-pressed'))
    expect(at.ariaLabel === orderButton && !at.innerText.trim(), `${when}, it is only a picture, always called "${orderButton}"`, at.ariaLabel)
    const wanted = JSON.stringify(waits ? { border: action, dots: action } : { border: clear, dots: '' })
    expect(JSON.stringify(look()) === wanted, `${when}, its border and its dot are ${wanted}`, look())
    // Arriving by the keys shows the tip.
    focusOn(page.field('Tipo')!)
    press('Tab')
    arrive(at)
    const tip = () => page.place.querySelector<HTMLElement>('[role="tooltip"]')!
    const text = waits ? waitsTip : goesOnTip
    await soon(() => tip().checkVisibility() && tip().textContent === text)
    expect(tip().checkVisibility() && tip().textContent === text, `${when}, its tip is "${text}"`, tip().textContent)
  }

  const stops = [...page.editor()!.querySelectorAll<HTMLElement>('button, select')].filter(({ tabIndex }) => tabIndex >= 0)
  expect(stops[0] === toggle() && stops[1] === page.field('Tipo') && stops[2] === page.field('Duração') && stops.every(({ tabIndex }) => !tabIndex),
    'the order button comes right before Tipo and Duração in tab order', stops.map(({ ariaLabel, textContent, tagName }) => ariaLabel ?? textContent ?? tagName))
  page.focused(page.field('Tipo'), 'Tipo', 'when the editor opens with the button')
  const { paddingRight, paddingTop } = getComputedStyle(page.editor()!), { right, top } = box(page.editor()!)
  const corner = { right: right - parseFloat(paddingRight), top: top + parseFloat(paddingTop) }
  expect(Math.abs(box(toggle()!).right - corner.right) <= 2 && Math.abs(box(toggle()!).top - corner.top) <= 2,
    'the button is in the top right corner', [box(toggle()!), corner])

  await shows(true, 'at first')
  const drawing = toggle()!.querySelector('svg')!.innerHTML
  await page.pick('Tipo', 'Subida')
  await page.click(orderButton)
  page.asks([{ kind: 'setOrderWaits', on: false }], 'pressing the button')
  page.focused(toggle(), 'the same button', 'after pressing it')
  await shows(false, 'turned off')
  expect(toggle()!.querySelector('svg')!.innerHTML !== drawing, 'the drawing changes along with the color', 'the same drawing')
  expect(page.chosen('Tipo') === 'Subida', 'what was being chosen stays', page.chosen('Tipo'))
  press('Escape')
  await page.settle()
  await page.open(lume.id)
  await shows(false, 'in another editor')
  await page.click(orderButton)
  page.asks([{ kind: 'setOrderWaits', on: true }], 'pressing it again')
  await shows(true, 'turned on again')
  const height = box(page.editor()!).height
  page.close()

  const byHand = await start(expect, { automaticOrder: false })
  await byHand.open(lume.id)
  expect(!!byHand.editor() && !button(byHand.editor()!, orderButton), 'without the automatic order there is no such button',
    byHand.editor()?.innerText ?? 'no editor')
  if (byHand.editor()) expect(Math.abs(box(byHand.editor()!).height - height) <= 1, `the button does not make the editor taller (${height} px)`,
    box(byHand.editor()!).height)
  byHand.close()
}

/** Tab accepts the suggestion of the editor, but never from the button, where it only goes on to Tipo and hides "· Tab". */
async function testTabOnTheButton(expect: Expect) {
  const { editor, ...rest } = scenes.editing.state
  const screen = open({ ...rest, automaticOrder: true, editor: { ...editor, orderWaits: true } })
  await pass(20)
  const at = button(screen.place, orderButton)
  if (at) {
    arrive(at)
    await pass(20)
    expect(!!button(screen.place, 'Aceitar') && !button(screen.place, 'Aceitar · Tab'),
      'with focus on the button, the "· Tab" hint disappears from Aceitar',
      screen.place.querySelector<HTMLElement>('.offer')?.innerText)
    expect(!!button(screen.place, 'Dispensar · Esc'),
      'with focus on the button, "· Esc" stays on Dispensar',
      screen.place.querySelector<HTMLElement>('.offer')?.innerText)
    screen.asked()
    const free = press('Tab')
    const asked = screen.asked()
    expect(free && !asked.length, 'Tab on the button goes on to the next control and accepts nothing', asked)
  } else expect(false, `the editor with a suggestion has the button "${orderButton}"`, screen.place.querySelector('.editor')?.textContent)
  const tipo = selectOf(screen.place.querySelector('.editor'), 'Tipo')
  if (tipo) arrive(tipo)
  await pass(20)
  expect(!!button(screen.place, 'Aceitar · Tab'),
    'returning focus to Tipo brings the "· Tab" hint back',
    screen.place.querySelector<HTMLElement>('.offer')?.innerText)
  const free = press('Tab')
  const [accepted] = screen.asked()
  expect(!free && accepted?.type === 'acceptSuggestion', 'Tab on Tipo still accepts the suggestion', accepted ?? 'nothing')
  screen.close()
}

/** Blocked types stay visible with their reason outside the <select>, so keyboard and screen-reader users always get it. */
async function testBlockedType(expect: Expect) {
  const screen = open(scenes.editingApart.state)
  await pass(20)
  const select = selectOf(screen.place.querySelector('.editor'), 'Tipo')
  const reason = scenes.editingApart.state.editor.choices.bassSwap.blocked!
  if (!select) {
    expect(false, 'the editor has the select called "Tipo"', screen.place.querySelector('.editor')?.textContent)
    return screen.close()
  }
  const blocked = [...select.options].filter(opt => opt.value === 'crossfade' || opt.value === 'bassSwap')
  expect(blocked.length === 2 && blocked.every(opt => opt.disabled), 'distant types are disabled in the select',
    [...select.options].map(opt => `${opt.value}:${opt.disabled}`))
  expect(described(select).includes(reason), 'a reader hears why blocked types cannot be used on Tipo', described(select))
  expect(screen.place.querySelector('.editor')!.textContent!.includes(reason),
    'the blocked reason is visible outside the select', screen.place.querySelector('.editor')!.textContent)
  screen.close()
}

/** Changing nothing (or picking what is already chosen) keeps the suggestion keys active and Salvar disabled. */
async function testSameChoice(expect: Expect) {
  const { suggestion } = scenes.editing.state.editor
  for (const [key, type] of [['Tab', 'acceptSuggestion'], ['Escape', 'dismissSuggestion']] as const) {
    const screen = open(scenes.editing.state)
    await pass(20)
    expect(!!button(screen.place, 'Aceitar · Tab') && !!button(screen.place, 'Dispensar · Esc'),
      'the buttons of the suggestion show their keys',
      screen.place.querySelector<HTMLElement>('.offer')?.innerText)
    expect(!!button(screen.place, saveButton)?.hasAttribute('disabled'),
      'Salvar starts disabled when nothing changed', button(screen.place, saveButton)?.outerHTML)
    screen.asked()
    press(key)
    const asked = JSON.stringify(screen.asked())
    expect(asked === JSON.stringify([{ type, suggestionId: suggestion.id }]), `${key} answers the suggestion`, asked)
    screen.close()
  }
}

/** The answers to the suggestion leave with it. The focus goes back to Tipo, and double click on Fechar cancels once. */
async function testAnswering(expect: Expect) {
  const { suggestion, ...editor } = scenes.editing.state.editor
  const screen = open(scenes.editing.state)
  await pass(20)
  screen.asked()
  const dismiss = button(screen.place, 'Dispensar')
  if (!dismiss) {
    expect(false, 'the editor has the button to dismiss the suggestion', screen.place.querySelector('.editor')?.textContent)
    return screen.close()
  }
  const wanted = JSON.stringify([{ type: 'dismissSuggestion', suggestionId: suggestion.id }])
  arrive(dismiss)
  dismiss.click()
  screen.show({ editor })
  await pass(20)
  const asked = JSON.stringify(screen.asked())
  expect(asked === wanted, 'the button dismisses the suggestion', asked)

  const { left, top, width, height } = box(button(screen.place, closeButton)!), at = { x: left + width / 2, y: top + height / 2 }
  pointer('pointerdown', at)
  pointer('pointerup', at)
  screen.show({ editor: undefined })
  await pass(20)
  pointer('pointerdown', at)
  pointer('pointerup', at)
  const both = JSON.stringify(screen.asked())
  expect(both === JSON.stringify([{ type: 'cancelTransition' }]), 'a double click on Fechar only closes', both)
  screen.close()
}

/** Checks stacked lanes, window bounds shifting from 16 -> 32 beats, bar ruler, and curve colors per type. */
async function testDrawing(expect: Expect) {
  const { suggestion: _, ...editor } = scenes.editing.state.editor
  const screen = open({ ...scenes.editing.state, editor })
  await pass(20)
  const root = screen.place.querySelector<HTMLElement>('.editor')!
  const chart = root.querySelector<HTMLElement>('.chart')
  const win = root.querySelector<HTMLElement>('.window')
  const ruler = root.querySelector<HTMLElement>('.ruler')
  if (!chart || !win || !ruler) {
    expect(false, 'the editor draws the chart, window and bar ruler', root.textContent ?? 'no editor')
    return screen.close()
  }
  expect(root.querySelectorAll('.lane').length === 2, 'the chart has two stacked lanes', root.querySelectorAll('.lane').length)
  const width4 = box(win).width
  const bars4 = ruler.querySelectorAll('span').length
  expect(bars4 === 4, '16 beats show 4 bars in the ruler', bars4)

  // Shift 16 -> 32 beats: window widens and bar ruler updates to 8.
  const durSelect = selectOf(root, 'Duração')!
  setSelectValue(durSelect, '32')
  await pass(20)
  const width8 = box(win).width
  const bars8 = ruler.querySelectorAll('span').length
  expect(bars8 === 8 && width8 > width4, '32 beats expand the window and show 8 bars', { bars8, width4, width8 })
  expect(!button(root, saveButton)?.hasAttribute('disabled'), 'changing 16 to 32 beats enables Salvar',
    button(root, saveButton)?.outerHTML)

  const reason = choices.crossfade.reason!
  expect(!!withText(root, reason), 'the duration limit reason is visible', root.textContent)

  const typeSelect = selectOf(root, 'Tipo')!
  for (const [type, { name }] of Object.entries(transitions)) {
    setSelectValue(typeSelect, type)
    await pass(20)
    const chartHtml = chart.innerHTML
    if (type === 'bassSwap') {
      expect(chartHtml.includes('var(--track-mint)') && chartHtml.includes('var(--track-peach)') && chartHtml.includes('stroke-dasharray="8 4"'),
        `in ${name}, volume (mint) and bass EQ (peach dashed) are drawn`, chartHtml)
    }
    if (type === 'crossfade') {
      expect(chartHtml.includes('var(--track-mint)') && !chartHtml.includes('var(--track-peach)'),
        `in ${name}, only volume (mint) is drawn`, chartHtml)
    }
    if (type === 'fade') {
      expect(chartHtml.includes('var(--track-mint)') && chartHtml.includes('var(--track-peach)'),
        `in ${name}, volume and incoming bass curves are drawn`, chartHtml)
    }
    if (type === 'cut') {
      expect(!!chart.querySelector('.cut-line') && !!selectOf(root, 'Duração')?.disabled,
        `in ${name}, a cut line is drawn and duration is disabled`, chartHtml)
    }
  }
  screen.close()
}

/** From 360 px to a wide window: everything fits without horizontal overflow. */
async function testSizes(expect: Expect) {
  const { suggestion, ...calm } = scenes.editing.state.editor
  const { queue } = scenes.editing.state, limitless = { ...choices, crossfade: { ...choices.crossfade, reason: undefined } }
  const long = Array(6).fill('Brisa Lume Pulso Maré').join(' ')
  const unbroken = '03_banda_inventada_-_musica_de_teste_(Official_Video)_remasterizada_320kbps'
  const states = {
    'no limit': { ...calm, choices: limitless }, 'a limit': calm, 'a suggestion': { ...calm, choices: limitless, suggestion },
    'a limit and a suggestion': { ...calm, suggestion }, 'the durations of Subida': { ...calm, transition: scenes.editingFade.state.editor.transition },
    'long names': { ...calm, from: long, suggestion }, 'names without spaces': { ...calm, from: unbroken, suggestion },
  }
  const names: Partial<Record<keyof typeof states, string>> = { 'long names': long, 'names without spaces': unbroken }
  type Case = keyof typeof states
  for (const width of [360, 600, 780, 1000, 1600]) {
    const { page, show, close } = openIn(width, 800, scenes.editing.state)
    for (const [name, editor] of Object.entries(states) as [Case, typeof calm][]) {
      show({ ...scenes.editing.state, editor, queue: [{ ...queue[0], name: names[name] ?? queue[0].name }, ...queue.slice(1)] })
      const at = page.querySelector<HTMLElement>('.editor')!, room = page.querySelector<HTMLElement>('.room')!
      const when = `with ${width} px and ${name}`, { left, right } = box(at)
      const controls = [...at.querySelectorAll<HTMLElement>('button, select')].filter(el => el.checkVisibility())
      const over = [at, room, page.documentElement].map(({ scrollWidth, clientWidth }) => scrollWidth - clientWidth)
      expect(over.every(px => px <= 0), `${when}, no horizontal overflow`, over)
      const bad = controls.filter(el => {
        const b = box(el)
        return b.left < left - 1 || b.right > right + 1 || b.width < 24 || b.height < 24
      })
      expect(!bad.length, `${when}, every control fits cleanly in the editor`, bad.map(el => el.outerHTML.slice(0, 80)))
    }
    close()
  }
}
