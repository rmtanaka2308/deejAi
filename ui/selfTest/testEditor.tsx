// Acceptance tests of changing a transition in the queue (#29, RF-39), from the request to the engine to the focus of the
// keyboard. The engine is false and speaks the contract, so this goes through the same connection as the app. Part of
// testScreen.tsx, for the same real page. What the real engine does is in tests/RoomEditorTests.cpp.
import { flushSync } from 'react-dom'
import { createRoot } from 'react-dom/client'
import type { Transport } from '../commands'
import { LiveRoom } from '../room/LiveRoom'
import { choices, scenes } from '../room/scenes'
import type { RoomState, Transition, TransitionType } from '../room/state'
import { button, motion, open, pass, soon, type Expect } from './openRoom'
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
  const field = (name: string) => [...editor()?.querySelectorAll('label') ?? []]
    .find(label => label.textContent!.startsWith(name))?.querySelector('select')
  await soon(() => !!row(brisa.id))

  /** Time for the answer and for the screen. A window behind the others, as in the CI, moves the focus without telling. */
  async function settle() {
    await pass(30)
    if (!document.hasFocus()) document.activeElement?.dispatchEvent(new FocusEvent('focusin', { bubbles: true }))
  }
  const page = {
    engine, place, row, change, editor, field, settle,
    title: () => editor()?.querySelector('h3')?.textContent,
    options: (name: string) => [...field(name)?.options ?? []].map(({ text }) => text).join(', '),
    chosen: (name: string) => field(name)?.selectedOptions[0]?.text,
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
    async pick(name: string, value: string) {
      const at = field(name)
      if (!at) return expect(false, `the editor has the field ${name}`, editor()?.innerText ?? 'no editor')
      focusOn(at)
      at.value = value
      at.dispatchEvent(new Event('change', { bubbles: true }))
      await settle()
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
  for (const test of [testApplying, testLateness, testLeaving, testSeparation, testOrderButton, testTabOnTheButton]) await test(expect)
  motion()
}

/** The whole way, with the mouse and then with the keys. Type and duration go together, so there is one step to undo. */
async function testApplying(expect: Expect) {
  for (const by of ['the mouse', 'the keys']) {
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

    await page.pick('Tipo', 'fade')
    await page.pick('Duração', '8')
    page.asks([], 'before Aplicar')
    await page.click('Aplicar')
    page.asks([apply('e1', 'fade', 8)], 'Aplicar, after changing the type and the duration')
    expect(!page.editor(), 'Aplicar closes the editor', page.title())
    expect(page.change(brisa.id)?.innerText === 'Transição · subida · 6 s', 'the row shows what was chosen', page.change(brisa.id)?.innerText)
    page.focused(page.change(brisa.id), 'the transition of the same song', 'after Aplicar')

    // A cut has no duration.
    await page.open()
    await page.pick('Tipo', 'cut')
    expect(!page.field('Duração'), 'Corte seco has no duration', page.options('Duração'))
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
  await page.pick('Duração', '32')
  const { editor } = page.engine.status
  const durations = choices.crossfade.durations.slice(0, 2)
  page.engine.tell({ editor: { ...editor!, choices: { ...choices, crossfade: { durations, usual: 16, reason: tooLate } } } })
  await page.settle()
  expect(page.options('Duração') === '4 segundos, 8 segundos', 'the durations that no longer fit leave the editor', page.options('Duração'))
  expect(page.chosen('Duração') === '8 segundos', 'the closest one that fits takes the place of the chosen one', page.chosen('Duração'))
  expect(page.editor()!.innerText.includes(tooLate), 'the editor says why', page.editor()!.innerText)
  page.focused(page.field('Duração'), 'Duração', 'when the durations change')

  // It may be late only when the request arrives.
  await page.pick('Tipo', 'bassSwap')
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
    await page.pick('Tipo', 'fade')
    await page.pick('Duração', '8')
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
    await page.pick('Duração', '32')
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
const level = (element: Element) => (box(element).top + box(element).bottom) / 2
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
  const stops = [...page.editor()!.querySelectorAll<HTMLElement>('button, select')]
  expect(stops[0] === toggle() && stops[1] === page.field('Tipo') && stops.every(({ tabIndex }) => tabIndex === 0),
    'the button comes right before Tipo in the order of the keys', stops.map(({ ariaLabel, textContent }) => ariaLabel ?? textContent))
  page.focused(page.field('Tipo'), 'Tipo', 'when the editor opens with the button')
  const title = page.editor()!.querySelector('h3')!
  const edge = box(page.editor()!).right - parseFloat(getComputedStyle(page.editor()!).paddingRight)
  expect(Math.abs(box(toggle()!).right - edge) <= 2 && Math.abs(level(toggle()!) - level(title)) <= 3,
    'the button is in the right corner, in the line of the title', [box(toggle()!), box(title), edge])

  await shows(true, 'at first')
  const drawing = toggle()!.querySelector('svg')!.innerHTML
  await page.pick('Tipo', 'fade')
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

/** Tab accepts the suggestion of the editor, but never from the button, where it only goes on to Tipo. */
async function testTabOnTheButton(expect: Expect) {
  const { editor, ...rest } = scenes.editing.state
  const screen = open({ ...rest, automaticOrder: true, editor: { ...editor, orderWaits: true } })
  await pass(20)
  const at = button(screen.place, orderButton)
  if (at) {
    focusOn(at)
    screen.asked()
    const free = press('Tab')
    const asked = screen.asked()
    expect(free && !asked.length, 'Tab on the button goes on to the next control and accepts nothing', asked)
  } else expect(false, `the editor with a suggestion has the button "${orderButton}"`, screen.place.querySelector('.editor')?.textContent)
  focusOn(screen.place.querySelector<HTMLElement>('.editor select'))
  const free = press('Tab')
  const [accepted] = screen.asked()
  expect(!free && accepted?.type === 'acceptSuggestion', 'Tab on Tipo still accepts the suggestion', accepted ?? 'nothing')
  screen.close()
}
