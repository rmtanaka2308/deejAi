// The work of a mashup in a real page (#483, #484). The first one is tried in LiveRoom, as in the app, over the false app of
// firstMashup.ts: the question about the model comes over the choice, the download takes the place of the work, and the
// focus goes with them. Then the two halves of a double click, and a long queue. Part of testScreen.tsx.
import { flushSync } from 'react-dom'
import { createRoot } from 'react-dom/client'
import type { RoomPlayback } from '../contract.generated'
import { LiveRoom } from '../room/LiveRoom'
import { manySongs, scenes } from '../room/scenes'
import type { QueuedSong, RoomAction, RoomState } from '../room/state'
import { brisa, firstMashup, lume, mare } from './firstMashup'
import { button, motion, open, pass, soon, type Expect } from './openRoom'
import { enter, press } from './testScreen'

const { mashup: choice, ...calm } = scenes.mashup.state
const working = scenes.separating.state.mashup
const playback: RoomPlayback = {
  state: 'playing', song: { id: 's0', name: 'Cais' }, startSample: 0, endSample: 9_600_000, changeSample: 9_600_000,
  sound: { mediaId: 'm0', startSample: 0, sourceOffsetSamples: 0, speed: 1, volume: [[0, 0]] },
}

async function testFirst(expect: Expect) {
  const app = firstMashup({ playback })
  const place = document.body.appendChild(document.createElement('div'))
  Object.assign(place.style, { position: 'fixed', inset: '0' })
  const root = createRoot(place)
  flushSync(() => root.render(<LiveRoom transport={app.transport} />))
  const questions = () => [...document.querySelectorAll<HTMLElement>('[role="alertdialog"]')]
  const titles = () => questions().map(question => question.querySelector('h2')!.textContent).join()
  const find = (name: string) => [...questions(), place].map(part => button(part, name)).find(Boolean)
  const work = () => place.querySelector<HTMLElement>('.job')

  function asks(wanted: object[], when: string) {
    const asked = app.asked().map(request => request.op === 'room' ? request.action : request)
    expect(JSON.stringify(asked) === JSON.stringify(wanted), `${when}, the page asks for ${JSON.stringify(wanted)}`, asked)
  }
  async function shows(wanted: string, when: string) {
    await soon(() => titles() === wanted)
    expect(titles() === wanted, `${when}, the question on the screen is "${wanted}"`, titles())
  }
  async function focusIs(what: string, where: () => Element | null | undefined, when: string) {
    await soon(() => !!where() && document.activeElement === where())
    expect(!!where() && document.activeElement === where(), `${when}, the focus is on ${what}`, document.activeElement?.outerHTML.slice(0, 120))
    // The app moved it by itself, and a window behind the others would not hear of it.
    enter(document.activeElement as HTMLElement)
  }
  async function use(name: string) {
    await soon(() => !!find(name))
    const found = find(name)
    if (!found) throw new Error(`There is no button ${name} in: ${document.body.innerText}`)
    enter(found)
    found.click()
    await pass(20)
  }

  try {
    await use('Mashup')
    await soon(() => !!place.querySelector('select[aria-label="Escolher voz"]'))
    const voice = () => place.querySelector<HTMLSelectElement>('select[aria-label="Escolher voz"]')!
    voice().value = brisa.id
    voice().dispatchEvent(new Event('change', { bubbles: true }))
    asks([{ kind: 'chooseMashup' }], 'pressing Mashup')

    await use('Aceitar mashup')
    await shows('Separar as músicas?', 'before the first mashup')
    await focusIs('Recusar', () => find('Recusar'), 'when the question opens')
    press('Escape')
    await shows('', 'after Esc')
    await focusIs('Aceitar mashup', () => find('Aceitar mashup'), 'after Esc in the question')
    asks([], 'after Esc in the question')
    expect(place.innerText.includes('Nada foi baixado.'), 'refusing says that nothing was downloaded', place.innerText.slice(0, 300))
    expect(voice().value === brisa.id, 'refusing keeps the pair that the person chose', voice().value)

    await use('Aceitar mashup')
    await shows('Separar as músicas?', 'the second time')
    // The person closes the window of the app, or tries to.
    const project = { unsaved: true, saving: false }
    app.change({ project: { ...project, asking: true } })
    await shows('Salvar a mixagem?', 'when the app is about to close')
    app.change({ project })
    await shows('Separar as músicas?', 'when the app does not close')
    await focusIs('Recusar', () => find('Recusar'), 'when the question comes back')
    asks([], 'while nobody answers')

    const accept = find('Aceitar e baixar (84 MB)')!
    accept.dispatchEvent(new MouseEvent('click', { bubbles: true, cancelable: true, detail: 2 }))
    await pass(20)
    asks([], 'the second half of the double click that opened the question')
    await use('Aceitar e baixar (84 MB)')
    await shows('', 'after accepting')
    asks([{ op: 'startJob', job: { kind: 'download_stem_model', accepted: true } }, { kind: 'cancelMashup' }], 'accepting')
    await focusIs('the work', work, 'when the download starts')
    app.download({ progress: 0.42 })
    await pass(20)
    const words = work()?.innerText.replace(/\s+/g, ' ').trim()
    expect(words === 'Baixando o modelo · 84 MB Voz de Brisa com a base de Lume 42% Cancelar', 'the work says how the download goes', words)
    press(' ')
    asks([{ kind: 'pause' }], 'pressing Space during the download')
    app.download({ state: 'failed', error: { code: 'JobUnavailable', path: 'job', message: 'Não foi possível baixar o modelo.' } })
    await focusIs('Mashup', () => find('Mashup'), 'when the download fails')

    await use('Tentar de novo')
    await focusIs('the work', work, 'when the person tries again')
    asks([{ op: 'startJob', job: { kind: 'download_stem_model' } }], 'trying again')
    await use('Cancelar')
    asks([{ op: 'cancelJob', jobId: 'j2' }, { kind: 'cancelMashup' }], 'cancelling the download')
    await focusIs('Mashup', () => find('Mashup'), 'after cancelling the download')
    expect(!work() && place.innerText.includes('Nada foi baixado.'), 'cancelling takes the work away and says so', place.innerText.slice(0, 300))

    await use('Mashup')
    await use('Aceitar mashup')
    expect(!titles(), 'who already accepted hears no question again', titles())
    asks([{ kind: 'chooseMashup' }, { op: 'startJob', job: { kind: 'download_stem_model' } }, { kind: 'cancelMashup' }], 'the second time')
    app.download({ state: 'done' })
    await soon(() => !!work()?.innerText.includes('Separando'))
    asks([{ kind: 'makeMashup', voiceId: mare.id, baseId: lume.id }], 'when the model arrives')
    await focusIs('the work', work, 'when the separation starts')
  } finally {
    root.unmount()
    place.remove()
  }
}

/** What takes the place of a button that left must not hear the second half of a double click. */
async function testDoubleClicks(expect: Expect) {
  const added = scenes.mashupReady.state
  const cases: [RoomState, string, RoomAction, Partial<RoomState>][] = [
    [calm, 'Mashup', { type: 'chooseMashup' }, { mashup: choice }],
    [{ ...calm, mashup: choice }, 'Aceitar mashup', { type: 'makeMashup', voiceId: 'mare', baseId: 'lume' }, { mashup: working }],
    [{ ...calm, mashup: working }, 'Cancelar', { type: 'cancelMashup' }, { mashup: undefined }],
    [added, 'Desfazer', { type: 'undo' }, { notices: [], queue: added.queue.slice(0, -1) }],
  ]
  for (const [state, name, action, after] of cases) {
    const screen = open(state)
    // The first one is in the header of the Sala.
    const inside = screen.place.querySelector('[aria-label="Fila"]')!
    const { left, top, width, height } = button(inside, name)!.getBoundingClientRect()
    const x = left + width / 2, y = top + height / 2
    function click(detail: number) {
      const event = new MouseEvent('click', { bubbles: true, cancelable: true, clientX: x, clientY: y, detail })
      document.elementFromPoint(x, y)!.dispatchEvent(event)
      return event.defaultPrevented
    }
    click(1)
    const asked = JSON.stringify(screen.asked())
    expect(asked === JSON.stringify([action]), `a click on ${name} asks for ${JSON.stringify(action)}`, asked)
    screen.show(after)
    expect(click(2), `the second half of a double click on ${name} goes nowhere`, document.elementFromPoint(x, y)!.outerHTML.slice(0, 120))
    screen.close()
  }
}

/** The songs count every time that something of theirs is drawn, but for the first one, which the player shows too. */
async function testLongQueue(expect: Expect) {
  let drawn = 0
  const { queue, ...rest } = manySongs(100)
  const watched = queue.map((song, i): QueuedSong => i ? {
    ...song, get name() { ++drawn; return song.name }, get ready() { ++drawn; return song.ready },
  } : song)
  const screen = open({ ...rest, queue: watched, mashup: working })
  function still(what: string, change: Partial<RoomState>) {
    drawn = 0
    screen.show(change)
    expect(!drawn, `${what} draws no song`, drawn)
  }
  expect(drawn >= 198, 'the test counts the songs that are drawn', drawn)
  still('the progress of a mashup', { mashup: { ...working, progress: 0.43 } })
  expect(screen.place.innerText.includes('43%'), 'the progress is on the screen', screen.place.innerText.slice(0, 300))

  drawn = 0
  screen.show({ mashup: choice })
  expect(drawn >= 198, 'the test counts the songs of the choice', drawn)
  still('the music that goes on', { playback: { ...screen.state.playback!, position: screen.state.playback!.position + 1 } })
  screen.close()
}

export async function testMashupWork(expect: Expect) {
  motion(false)
  await testFirst(expect)
  await testDoubleClicks(expect)
  await testLongQueue(expect)
  motion()
}
