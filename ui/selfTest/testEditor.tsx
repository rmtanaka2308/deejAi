// Acceptance tests of changing a transition in the queue (#29, RF-39), from the request to the engine to the focus of the
// keyboard. The engine is false and speaks the contract, so this goes through the same connection as the app. Part of
// testScreen.tsx, for the same real page. What the real engine does is in tests/RoomEditorTests.cpp.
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

type Editor = Omit<NonNullable<RoomState['editor']>, 'suggestion'> & { id: string }
type Status = Pick<RoomState, 'blocked' | 'queue' | 'notices' | 'automaticOrder'> &
  { revision: number, suggestionsOn: boolean, playback?: object, editor?: Editor }
type Asked = { op: string, action?: { kind: string, songId?: string, on?: boolean, transition?: Pick<Transition, 'type' | 'beats'> } }

const smooth: Transition = { type: 'crossfade', beats: 16, seconds: 8 }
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
    /** What happens without the person asking. */
    tell(next: Partial<Status>) {
      change(next)
      listeners.forEach(receive => receive(JSON.stringify(status)))
    },
    refuse(reason?: string) { refusal = reason },
    /** What was asked of the Sala since the last time. */
    asked: () => asked.splice(0).map(({ action }) => action),
  }
}

/** The choices with this name in the editor, `Tipo` or `Duração`: a radiogroup of buttons, where Tab stops at the chosen one. */
const group = (inside: Element | null | undefined, name: string) =>
  [...inside?.querySelectorAll<HTMLElement>('[role="radiogroup"]') ?? []].find(({ ariaLabel }) => ariaLabel === name)
const optionsOf = (inside: Element | null | undefined, name: string) =>
  [...group(inside, name)?.querySelectorAll<HTMLElement>('button[role="radio"]') ?? []]
const chosenOf = (inside: Element | null | undefined, name: string) => optionsOf(inside, name).find(({ ariaChecked }) => ariaChecked === 'true')

/** As the keys do. A window behind the others, as in the CI, gives the focus without telling the page. */
function arrive(at: HTMLElement) {
  focusOn(at)
  if (!document.hasFocus()) at.dispatchEvent(new FocusEvent('focusin', { bubbles: true }))
}

async function start(expect: Expect, { automaticOrder = true } = {}) {
  const engine = falseEngine(automaticOrder)
  const place = document.body.appendChild(document.createElement('div'))
  Object.assign(place.style, { position: 'fixed', inset: '0' })
  const root = createRoot(place)
  flushSync(() => root.render(<LiveRoom transport={engine.transport} />))
  const row = (id: string) => place.querySelector<HTMLElement>(`li[data-song="${id}"]`)
  const change = (id: string) => row(id)?.querySelector<HTMLElement>('[aria-expanded]')
  const editor = () => place.querySelector<HTMLElement>('.editor')
  /** What has the focus among those choices. */
  const field = (name: string) => chosenOf(editor(), name)
  await soon(() => !!row(brisa.id))

  /** Time for the answer and for the screen. A window behind the others, as in the CI, moves the focus without telling. */
  async function settle() {
    await pass(30)
    if (!document.hasFocus()) document.activeElement?.dispatchEvent(new FocusEvent('focusin', { bubbles: true }))
  }
  const page = {
    engine, place, row, change, editor, field, settle,
    title: () => editor()?.querySelector('h3')?.textContent,
    options: (name: string) => optionsOf(editor(), name).map(({ ariaLabel }) => ariaLabel).join(', '),
    chosen: (name: string) => field(name)?.ariaLabel,
    spoken: () => place.querySelector('[role="status"]')!.textContent!.trim(),
    notices: () => [...place.querySelectorAll('.notices > *')].map(({ textContent }) => textContent).join(' | '),
    async open(id = brisa.id) {
      const at = change(id)
      if (at) arrive(at)
      // As Enter does.
      at?.click()
      await soon(() => !!editor())
      await settle()
      engine.asked()
      return !!editor()
    },
    async pick(name: string, value: string, by: 'the mouse' | 'the keys' = 'the mouse') {
      const options = optionsOf(editor(), name), at = options.find(({ ariaLabel }) => ariaLabel === value)
      if (!at) return expect(false, `the editor has ${value} in ${name}`, page.options(name) || 'no such group of choices')
      if (by === 'the mouse') {
        arrive(at)
        at.click()
      } else {
        arrive(field(name)!)
        for (let i = 0; i < options.length && field(name)?.ariaLabel !== value; ++i) flushSync(() => { press('ArrowRight') })
      }
      await settle()
      expect(page.chosen(name) === value, `${by} chooses ${value} in ${name}`, page.chosen(name) ?? 'nothing')
      page.focused(field(name), value, `after choosing it with ${by}`)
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
    testBlockedType, testTipInTheWindow, testSameChoice, testAnswering, testDrawing, testSizes]) await test(expect)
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

    await page.pick('Tipo', 'Subida', by)
    await page.pick('Duração', '6 segundos', by)
    page.asks([], 'before Aplicar')
    await page.click('Aplicar')
    page.asks([apply('e1', 'fade', 8)], 'Aplicar, after changing the type and the duration')
    expect(!page.editor(), 'Aplicar closes the editor', page.title())
    expect(page.change(brisa.id)?.innerText === 'Transição · subida · 6 s', 'the row shows what was chosen', page.change(brisa.id)?.innerText)
    page.focused(page.change(brisa.id), 'the transition of the same song', 'after Aplicar')

    // A cut has no duration.
    await page.open()
    await page.pick('Tipo', 'Corte seco', by)
    expect(!group(page.editor(), 'Duração'), 'Corte seco has no duration', page.options('Duração'))
    await page.click('Aplicar')
    page.asks([apply('e2', 'cut', 0)], 'Aplicar with Corte seco')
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
  await page.pick('Duração', '16 segundos')
  const { editor } = page.engine.status
  const durations = choices.crossfade.durations.slice(0, 2)
  page.engine.tell({ editor: { ...editor!, choices: { ...choices, crossfade: { durations, usual: 16, reason: tooLate } } } })
  await page.settle()
  expect(page.options('Duração') === '4 segundos, 8 segundos', 'the durations that no longer fit leave the editor', page.options('Duração'))
  expect(page.chosen('Duração') === '8 segundos', 'the closest one that fits takes the place of the chosen one', page.chosen('Duração'))
  expect(page.editor()!.innerText.includes(tooLate), 'the editor says why', page.editor()!.innerText)
  page.focused(page.field('Duração'), 'Duração', 'when the durations change')

  // It may be late only when the request arrives.
  await page.pick('Tipo', 'Troca de graves')
  page.engine.refuse(tooLate)
  await page.click('Aplicar')
  expect(page.notices().includes(tooLate), 'a refusal is said to the person', page.notices())
  expect(page.chosen('Tipo') === 'Troca de graves', 'after a refusal, the editor stays with what was chosen', page.chosen('Tipo') ?? 'no editor')

  const reason = 'A troca para esta música já vai começar.'
  const [first, ...others] = page.engine.status.queue
  page.engine.refuse()
  page.engine.tell({ queue: [{ ...first, blocked: reason }, ...others] })
  await page.settle()
  page.engine.asked()
  await page.click('Aplicar')
  page.asks([], 'Aplicar right before the change')
  page.close()
}

async function testLeaving(expect: Expect) {
  const page = await start(expect)
  for (const how of ['Esc', 'Cancelar']) {
    if (!await page.open()) {
      expect(false, 'the editor opens', page.notices() || 'no editor')
      break
    }
    await page.pick('Tipo', 'Subida')
    await page.pick('Duração', '6 segundos')
    if (how === 'Esc') press('Escape')
    else await page.click('Cancelar')
    await page.settle()
    page.asks([{ kind: 'cancelTransition' }], how)
    expect(!page.editor() && page.change(brisa.id)?.innerText === 'Transição · suave · 8 s', `${how} leaves the transition as it was`,
      page.change(brisa.id)?.innerText)
    page.focused(page.change(brisa.id), 'the transition of the same song', `after ${how}`)
    // What was given up does not come back.
    await page.open()
    expect(page.chosen('Tipo') === 'Troca suave', `after ${how}, the editor opens again without the old choice`, page.chosen('Tipo'))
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
    await page.pick('Duração', '16 segundos')
    const spoken = page.spoken()
    page.engine.tell({ queue: [...queue], editor: undefined })
    await page.settle()
    expect(!page.editor(), `the editor closes when ${when}`, page.title())
    page.focused(wanted(), 'the transition that took its place', `when ${when}`)
    expect(!page.notices() && page.spoken() === spoken, `nothing is said when ${when}`, [page.notices(), page.spoken()])
    page.asks([], `when ${when}`)
  }

  // Who is somewhere else stays there.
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

  // Shift + Tab from Tipo gets to it: it is right before, and nothing changes the order of the page.
  const stops = [...page.editor()!.querySelectorAll<HTMLElement>('button')].filter(({ tabIndex }) => tabIndex >= 0)
  expect(stops[0] === toggle() && stops[1] === page.field('Tipo') && stops[2] === page.field('Duração') && stops.every(({ tabIndex }) => !tabIndex),
    'the button comes right before Tipo in the order of the keys', stops.map(({ ariaLabel, textContent }) => ariaLabel ?? textContent))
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
  // The choice is not about this edit.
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
  const tipo = chosenOf(screen.place, 'Tipo')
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

const tipOn = (place: HTMLElement) => [...place.querySelectorAll<HTMLElement>('[role="tooltip"]')].find(tip => tip.checkVisibility())
/** What a reader says about an element after its name. */
const described = (element?: Element) => element ? [element.getAttribute('aria-description'),
  ...(element.getAttribute('aria-describedby') ?? '').split(' ').map(id => id && element.ownerDocument.getElementById(id)?.textContent)].join(' ') : ''

/** The arrows also reach a type that cannot be used, to say why, and the choice stays. */
async function testBlockedType(expect: Expect) {
  const screen = open(scenes.editingApart.state)
  await pass(20)
  const type = (name: string) => optionsOf(screen.place, 'Tipo').find(({ ariaLabel }) => ariaLabel === name)
  const blocked = type('Troca de graves'), rise = type('Subida')
  if (!blocked || !rise) {
    expect(false, 'the editor has the types as a group of choices called "Tipo"', screen.place.querySelector('.editor')?.textContent)
    return screen.close()
  }
  const reason = scenes.editingApart.state.editor.choices.bassSwap.blocked!
  screen.asked()
  press('ArrowLeft')
  if (!document.hasFocus()) blocked.dispatchEvent(new FocusEvent('focusin', { bubbles: true }))
  await soon(() => !!tipOn(screen.place)?.textContent?.includes(reason))
  expect(document.activeElement === blocked && !!tipOn(screen.place)?.textContent?.includes(reason),
    'the left arrow goes from Subida to Troca de graves, which says why it cannot be used',
    [document.activeElement?.ariaLabel, tipOn(screen.place)?.textContent])
  expect(described(blocked).includes(reason), 'a reader hears why Troca de graves cannot be used', described(blocked))
  blocked.click()
  await pass(20)
  expect(chosenOf(screen.place, 'Tipo') === rise && !screen.asked().length, 'a type that cannot be used is never chosen',
    chosenOf(screen.place, 'Tipo')?.ariaLabel)

  // With the mouse. The name opens out of the editor, or it would hide what the person compares.
  focusOn(null)
  const cut = type('Corte seco')!
  cut.dispatchEvent(new PointerEvent('pointerover', { bubbles: true, pointerType: 'mouse', relatedTarget: document.body }))
  await soon(() => !!tipOn(screen.place)?.textContent?.startsWith('Corte seco'))
  const tip = tipOn(screen.place), editor = box(screen.place.querySelector('.editor')!)
  expect(tip?.textContent === 'Corte seco: uma música para e a outra começa na hora, sem misturar.' &&
    (box(tip).top >= editor.bottom || box(tip).bottom <= editor.top), 'the mouse on Corte seco says what it does, out of the editor',
  [tip?.textContent, tip && box(tip), editor])
  screen.close()
}

/** In a low window that was scrolled, the name fits neither under the editor nor over it. It may be all there is to say why a type is blocked. */
async function testTipInTheWindow(expect: Expect) {
  const screen = open(scenes.editing.state)
  const editor = screen.place.querySelector('.editor')!, margin = 20
  // A person would scroll until here. The window of the test keeps its size, so the page is told of a lower one.
  Object.assign(screen.place.style, { bottom: 'auto', height: innerHeight + 'px', top: margin - box(editor).top + 'px' })
  const height = box(editor).bottom + margin, real = Object.getOwnPropertyDescriptor(window, 'innerHeight')!
  Object.defineProperty(window, 'innerHeight', { configurable: true, value: height })
  try {
    const { name } = transitions.bassSwap, at = optionsOf(screen.place, 'Tipo').find(({ ariaLabel }) => ariaLabel === name)!
    at.dispatchEvent(new PointerEvent('pointerover', { bubbles: true, pointerType: 'mouse', relatedTarget: document.body }))
    await soon(() => !!tipOn(screen.place)?.textContent?.startsWith(name))
    const tip = tipOn(screen.place), of = box(at)
    expect(!!tip && box(tip).top >= 0 && box(tip).bottom <= height && (box(tip).bottom <= of.top || box(tip).top >= of.bottom),
      `in a low window (${height} px), the name of ${name} is whole and not over its button`, [tip && box(tip), of])
  } finally {
    Object.defineProperty(window, 'innerHeight', real)
  }
  screen.close()
}

/** Pressing what is already chosen changes nothing, so the keys still answer the suggestion. */
async function testSameChoice(expect: Expect) {
  const { suggestion } = scenes.editing.state.editor
  for (const [key, type] of [['Tab', 'acceptSuggestion'], ['Escape', 'dismissSuggestion']] as const) {
    const screen = open(scenes.editing.state)
    await pass(20)
    for (const name of ['Tipo', 'Duração']) {
      const chosen = chosenOf(screen.place, name)!
      arrive(chosen)
      flushSync(() => chosen.click())
    }
    expect(!!button(screen.place, 'Aceitar · Tab') && !!button(screen.place, 'Dispensar · Esc'),
      'after pressing the type and the duration that were chosen, the buttons of the suggestion still show their keys',
      screen.place.querySelector<HTMLElement>('.offer')?.innerText)
    screen.asked()
    press(key)
    const asked = JSON.stringify(screen.asked())
    expect(asked === JSON.stringify([{ type, suggestionId: suggestion.id }]), `after that, ${key} still answers the suggestion`, asked)
    screen.close()
  }
}

/** The answers to the suggestion leave with it. The focus goes to Tipo, and the second half of a double click does nothing. */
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
  expect(!!chosenOf(screen.place, 'Tipo') && document.activeElement === chosenOf(screen.place, 'Tipo'),
    'after the suggestion is dismissed by its button, the focus is on Tipo', document.activeElement?.outerHTML.slice(0, 120))

  const { left, top, width, height } = box(button(screen.place, 'Cancelar')!), at = { x: left + width / 2, y: top + height / 2 }
  pointer('pointerdown', at)
  pointer('pointerup', at)
  screen.show({ editor: undefined })
  await pass(20)
  pointer('pointerdown', at)
  pointer('pointerup', at)
  const both = JSON.stringify(screen.asked())
  expect(both === JSON.stringify([{ type: 'cancelTransition' }]), 'a double click on Cancelar only cancels', both)
  screen.close()
}

type Line = { x: number, y: number }[]
/** The points of a line of the drawing, where they are on the screen. */
function pointsOf(path: SVGPathElement): Line {
  const matrix = path.getScreenCTM()!, length = path.getTotalLength()
  return Array.from({ length: 401 }, (_, i) => path.getPointAtLength(length * i / 400).matrixTransform(matrix)).map(({ x, y }) => ({ x, y }))
}

/**
 * The volume of the two songs. `.edge-out` is the line of the one that leaves and `.edge-into` the one that enters. The
 * places are measured on the screen, so this holds for any way of drawing them.
 */
async function testDrawing(expect: Expect) {
  const { suggestion: _, ...editor } = scenes.editing.state.editor
  const screen = open({ ...scenes.editing.state, editor })
  await pass(20)
  const part = (name: string) => screen.place.querySelector<SVGElement>('.editor ' + name)
  const lines = (name: string) => [...screen.place.querySelectorAll<SVGPathElement>('.editor .picture ' + name)].map(pointsOf)
  if (!part('.picture') || !lines('.edge-out').length || !lines('.edge-into').length) {
    expect(false, 'the editor draws the volume of the two songs', screen.place.querySelector('.editor')?.textContent ?? 'no editor')
    return screen.close()
  }
  const choose = (name: string, value: string) => {
    const at = optionsOf(screen.place, name).find(({ ariaLabel }) => ariaLabel === value)
    expect(!!at, `the editor has ${value} in ${name}`, optionsOf(screen.place, name).map(({ ariaLabel }) => ariaLabel))
    flushSync(() => at?.click())
  }
  const lowest = (line: Line) => Math.max(...line.map(({ y }) => y)), highest = (line: Line) => Math.min(...line.map(({ y }) => y))
  /** Where the song that enters starts to be heard, and where it gets to its full volume. */
  const change = (into: Line) => ({ from: Math.min(...into.map(({ x }) => x)),
    // The curve gets there almost flat, so one whole pixel would be many of them too soon in a wide window.
    to: Math.min(...into.filter(({ y }) => y <= highest(into) + 0.05).map(({ x }) => x)) })
  /** How loud a line is right before `x`, from 0 to 1. */
  const before = (line: Line, x: number) => {
    const at = line.filter(point => point.x < x - 2).sort((a, b) => b.x - a.x)[0]
    return at ? (lowest(line) - at.y) / (lowest(line) - highest(line)) : 0
  }
  const step = (line: Line) => change(line).to - change(line).from <= 2

  // Longer in the drawing too, and each duration is under the point where its change ends.
  const widths = ['4 segundos', '8 segundos', '16 segundos'].map(value => {
    choose('Duração', value)
    const [into] = lines('.edge-into'), [out] = lines('.edge-out'), { from, to } = change(into), under = box(chosenOf(screen.place, 'Duração') ?? screen.place)
    expect(under.top >= box(part('.picture')!).bottom - 2 && to >= under.left - 2 && to <= under.right + 2,
      `${value} is under the drawing, where the change ends`, { to, under })
    const middle = (from + to) / 2
    expect([out, into].every(line => before(line, middle) > 0.2 && before(line, middle) < 0.8) && before(out, from) > 0.95 && before(out, to + 4) < 0.1,
      `in Troca suave with ${value}, one goes down while the other goes up`, [out, into].map(line => before(line, middle)))
    return to - from
  })
  expect(widths[0] < widths[1] && widths[1] < widths[2], 'a longer change is wider in the drawing', widths)

  // The end of what fits, only while there is one, with the reason after it.
  const wall = part('.wall'), { reason } = choices.crossfade, written = withText(screen.place.querySelector('.editor')!, reason!)
  const last = box(optionsOf(screen.place, 'Duração').at(-1)!)
  expect(!!wall && !!written && box(wall).left >= last.right - 2 && box(wall).right <= box(part('.picture')!).right && box(written).top >= box(part('.picture')!).bottom,
    'the limit is a line after the longest duration, with its reason under the drawing', [wall && box(wall), last, written?.textContent])
  for (const name of ['Tipo', 'Duração'])
    expect(described(group(screen.place, name)).includes(reason!), `a reader hears the reason of the limit in ${name}`, described(group(screen.place, name)))
  // Everything in the drawing is also said in words.
  expect(!!part('.picture')!.closest('[aria-hidden="true"]') && !!wall && !wall.textContent, 'a reader skips the drawing', part('.picture')!.outerHTML.slice(0, 120))

  for (const [type, { name, help }] of Object.entries(transitions)) {
    const option = optionsOf(screen.place, 'Tipo').find(({ ariaLabel }) => ariaLabel === name)
    expect(described(option).toLowerCase().includes(help.toLowerCase()), `a reader hears what ${name} does`, described(option))
    choose('Tipo', name)
    expect(!document.getAnimations().some(({ effect }) => effect instanceof KeyframeEffect && effect.target?.closest('.picture')),
      `with less motion, the drawing of ${name} changes at once`, 'an animation')
    const outs = lines('.edge-out'), intos = lines('.edge-into')
    if (type === 'bassSwap') {
      const [upper, lower] = intos.map(change), end = Math.max(...outs[0].map(({ x }) => x))
      expect(intos.length === 2 && outs.length === 2 && !step(intos[0]) && step(intos[1]) && lower.from > upper.from + 2,
        'in Troca de graves, the next song rises and the bass changes at once, in the middle of the change', intos.map(change))
      expect(before(outs[0], (upper.from + lower.from) / 2) > 0.95 && before(outs[0], lower.from) > 0.95
        && before(intos[0], lower.from) > 0.9 && before(intos[0], end) > 0.95 && before(outs[0], end + 4) < 0.1,
      'in Troca de graves, the current stays whole until the middle, when the next is already full, and only then it falls to the end',
      { middle: lower.from, end, out: [before(outs[0], (upper.from + lower.from) / 2), before(outs[0], lower.from)],
        into: [before(intos[0], lower.from), before(intos[0], end)], outEnd: before(outs[0], end + 4) })
      expect(!part('.wall'), 'without a limit there is no line for it', 'a line')
    }
    if (type === 'fade') {
      const [into] = intos, { from, to } = change(into)
      expect(to - from > 8 && before(into, to) > 0.3 && before(into, to) < 0.9 && before(outs[0], to) < 0.1,
        'in Subida, the next song goes up alone at the end and gets its bass all at once', [before(into, to), before(outs[0], to)])
    }
    if (type === 'cut') expect(intos.length === 1 && step(intos[0]) && before(outs[0], change(intos[0]).from) > 0.95 && !group(screen.place, 'Duração'),
      'in Corte seco, one stops where the other starts, without durations', intos.map(change))
  }
  screen.close()
}

/** From 360 px to a wide window. Letters change from one system to another, so the heights of the approved drawing have some room. */
async function testSizes(expect: Expect) {
  const { suggestion, ...calm } = scenes.editing.state.editor
  const { queue } = scenes.editing.state, limitless = { ...choices, crossfade: { ...choices.crossfade, reason: undefined } }
  const long = Array(6).fill('Brisa Lume Pulso Maré').join(' ')
  // The name of a file, for a song without a title.
  const unbroken = '03_banda_inventada_-_musica_de_teste_(Official_Video)_remasterizada_320kbps'
  const states = {
    'no limit': { ...calm, choices: limitless }, 'a limit': calm, 'a suggestion': { ...calm, choices: limitless, suggestion },
    'a limit and a suggestion': { ...calm, suggestion }, 'the durations of Subida': { ...calm, transition: scenes.editingFade.state.editor.transition }, 'long names': { ...calm, from: long, suggestion },
    'names without spaces': { ...calm, from: unbroken, suggestion },
  }
  const names: Partial<Record<keyof typeof states, string>> = { 'long names': long, 'names without spaces': unbroken }
  type Case = keyof typeof states
  const tallest: Record<number, Partial<Record<Case, number>>> = {
    1000: { 'no limit': 126, 'a limit': 136, 'a suggestion': 172 },
    360: { 'no limit': 220, 'a limit and a suggestion': 376 },
  }
  for (const width of [360, 600, 780, 1000, 1600]) {
    const { page, show, close } = openIn(width, 800, scenes.editing.state)
    for (const [name, editor] of Object.entries(states) as [Case, typeof calm][]) {
      show({ ...scenes.editing.state, editor, queue: [{ ...queue[0], name: names[name] ?? queue[0].name }, ...queue.slice(1)] })
      const at = page.querySelector<HTMLElement>('.editor')!, room = page.querySelector<HTMLElement>('.room')!
      const when = `with ${width} px and ${name}`, { left, right, height } = box(at)
      const buttons = [...at.querySelectorAll<HTMLElement>('button')].filter(button => button.checkVisibility())
      const parts = [...buttons, ...at.querySelectorAll<HTMLElement>('small, strong')].filter(part => part.checkVisibility()).map(box)
      const over = [at, room, page.documentElement].map(({ scrollWidth, clientWidth }) => scrollWidth - clientWidth)
      expect(over.every(px => px <= 0) && parts.every(part => part.left >= left && part.right <= right), `${when}, everything fits in the editor`,
        [over, parts.filter(part => part.left < left || part.right > right)])
      const drawing = box(at.querySelector('.stage')!), [from, to] = [...at.querySelectorAll('.stage span:not(.wall)')].map(name => {
        // Its letters, which may go out of its own box.
        const letters = page.createRange()
        letters.selectNodeContents(name)
        return letters.getBoundingClientRect()
      })
      expect(from.left >= drawing.left && from.right <= to.left && to.right <= drawing.right && Math.min(from.top, to.top) >= drawing.top,
        `${when}, the two names are inside the drawing and apart`, [drawing, from, to])
      const places = buttons.map(box)
      const wrong = buttons.filter((_, i) => places[i].width < 24 || places[i].height < 24 || places.some((other, j) => j > i &&
        places[i].left < other.right - 1 && other.left < places[i].right - 1 && places[i].top < other.bottom - 1 && other.top < places[i].bottom - 1))
      expect(optionsOf(at, 'Duração').length === 3 && !wrong.length, `${when}, the buttons are easy to press and none is over another`,
        wrong.map(({ ariaLabel, textContent }) => ariaLabel ?? textContent))
      const most = tallest[width]?.[name]
      if (most) expect(height <= most, `${when}, the editor has at most ${most} px of height`, Math.round(height))
    }
    close()
  }
}
