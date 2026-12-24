// Tries the Sala screen in a real page, where things have a place, a focus and animations. The self-test program runs it
// in the window of the app, and scenes.html?testar in any browser. The engine here is false: it only does what is asked.
import { flushSync } from 'react-dom'
import { createRoot } from 'react-dom/client'
import { Room } from '../room/Room'
import { preview } from '../room/rules'
import { manySongs, scenes } from '../room/scenes'
import type { RoomAction, RoomState } from '../room/state'
import { clock } from '../room/texts'
import { testSaveQuestion } from './testSaveQuestion'

/** `what` says what should happen, and `got` what happened instead. Someone reads both in a log, without the screen. */
type Expect = (ok: boolean, what: string, got: unknown) => void
type Point = { x: number, y: number }

const pass = (ms: number) => new Promise(done => setTimeout(done, ms))
const near = (value: number | undefined, wanted: number) => value !== undefined && Math.abs(value - wanted) <= 1
/** The engine below takes 30 ms to put a moved song in its place. */
const answered = () => pass(60)
const settled = () => Promise.race([pass(1000), Promise.allSettled(document.getAnimations().map(a => a.finished))])

function open(first: RoomState) {
  let state = first
  const place = document.body.appendChild(document.createElement('div'))
  const root = createRoot(place)
  const actions: RoomAction[] = []
  function act(action: RoomAction) {
    actions.push(action)
    const { playback } = state
    if (action.type === 'seek' && playback) show({ playback: { ...playback, position: action.seconds } })
    if (action.type === 'moveSong') setTimeout(() => show({ queue: preview(state.queue, action).songs }), 30)
  }
  function show(change: Partial<RoomState>) {
    state = { ...state, ...change }
    flushSync(() => root.render(<Room state={state} act={act} />))
  }
  show({})
  return {
    place, show,
    get state() { return state },
    /** What was asked since the last time. */
    asked: () => actions.splice(0),
    close() { root.unmount(); place.remove() },
  }
}

let pressed: Element | undefined
/**
 * Without `held` in a move, the button was let go where the page could not see it: another window or a system menu.
 * The pen is another pointer, that may be used while the mouse holds something.
 */
function pointer(
  type: 'pointerdown' | 'pointermove' | 'pointerup', { x, y }: Point,
  { held = type !== 'pointerup', pen = false } = {},
) {
  const at = document.elementFromPoint(x, y) ?? document.body
  const where = { bubbles: true, cancelable: true, clientX: x, clientY: y }
  at.dispatchEvent(new PointerEvent(type, { ...where, pointerId: pen ? 2 : 1, pointerType: pen ? 'pen' : 'mouse',
    isPrimary: true, button: type === 'pointermove' ? -1 : 0, buttons: Number(held) }))
  if (type === 'pointerdown') {
    pressed = at
    focusOn(at.closest<HTMLElement>('button, [tabindex]'))
  }
  if (type !== 'pointerup') return
  // The browser clicks on what holds both ends.
  let both = pressed
  while (both && !both.contains(at)) both = both.parentElement ?? undefined
  both?.dispatchEvent(new MouseEvent('click', { ...where, detail: 1 }))
}
/** The browser does this right after a pointerdown, and what had the focus loses it. */
function focusOn(next: HTMLElement | null) {
  const last = document.activeElement as HTMLElement
  if (last === (next ?? document.body)) return
  if (next) next.focus()
  else last.blur()
  // A window behind the others, as in the CI, moves the focus without telling the page.
  if (!document.hasFocus()) last.dispatchEvent(new FocusEvent('focusout', { bubbles: true }))
}
const leaveWindow = () => dispatchEvent(new FocusEvent('blur'))
const press = (key: string) =>
  (document.activeElement ?? document.body).dispatchEvent(new KeyboardEvent('keydown', { key, bubbles: true, cancelable: true }))

async function testBar(expect: Expect) {
  // Maré, at 144 of 240 seconds.
  const screen = open(scenes.playing.state)
  const bar = screen.place.querySelector<HTMLElement>('[role="slider"]')
  if (!bar) {
    expect(false, 'the player has an element with role="slider"', 'none')
    return screen.close()
  }
  const { left, width, top, height } = bar.getBoundingClientRect()
  const at = (part: number) => ({ x: left + width * part, y: top + height / 2 })
  const playback = () => screen.state.playback!
  function shows(seconds: number, when: string) {
    // The first time in the player, wherever it is. The second one is the length of the song.
    const times = screen.place.querySelector<HTMLElement>('[aria-label="Reprodução"]')!.innerText.match(/\d+:\d\d/g)
    expect(times?.length === 2 && times[0] === clock(seconds), `${when}, the clock shows ${clock(seconds)}`, times?.join(' of '))
  }
  function jumps(wanted: number | undefined, when: string) {
    const asked = screen.asked()
    const [first] = asked
    expect(wanted === undefined ? !asked.length
      : asked.length === 1 && first.type === 'seek' && first.songId === 'mare' && near(first.seconds, wanted),
    `${when}, the screen asks for ${wanted === undefined ? 'nothing' : `one jump to ${wanted} s of "mare"`}`, asked)
  }

  pointer('pointerdown', at(0.25))
  await pass(20)
  shows(60, 'with the mouse pressed at 25% of the bar')
  pointer('pointermove', at(0.5))
  screen.show({ playback: { ...playback(), position: 146 } })
  await pass(20)
  shows(120, 'with the mouse held at 50% while the music goes on')
  pointer('pointermove', at(0.75))
  jumps(undefined, 'before letting the mouse go')
  pointer('pointerup', at(0.75))
  jumps(180, 'letting the mouse go at 75%')
  screen.show({ playback: { ...playback(), state: 'paused' } })
  pointer('pointerdown', at(0.1))
  pointer('pointerup', at(0.1))
  jumps(24, 'clicking at 10% with the music paused')

  pointer('pointerdown', at(0.5))
  press('Escape')
  pointer('pointerup', at(0.5))
  jumps(undefined, 'after Esc during a drag')
  pointer('pointerdown', at(0.5))
  pointer('pointermove', at(0.75), { held: false })
  await pass(20)
  shows(24, 'with the button let go outside the window')
  pointer('pointerup', at(0.75))
  jumps(undefined, 'after the button was let go outside the window')
  pointer('pointerdown', at(0.5))
  leaveWindow()
  await pass(20)
  shows(24, 'when the window loses the focus during a drag')
  pointer('pointerup', at(0.5))
  jumps(undefined, 'after the window lost the focus during a drag')
  pointer('pointerdown', at(0.5))
  pointer('pointerdown', at(0.25), { pen: true })
  pointer('pointermove', at(0.3), { pen: true })
  await pass(20)
  shows(120, 'with the mouse held at 50% and a pen on the bar')
  pointer('pointerup', at(0.3), { pen: true })
  jumps(undefined, 'letting go a pen while the mouse is held')
  pointer('pointerup', at(0.5))
  jumps(120, 'letting the mouse go at 50% after the pen')
  pointer('pointerdown', at(0.5))
  const { song } = playback()
  screen.show({ playback: { ...playback(), song: { ...song, id: 'other' } } })
  pointer('pointerup', at(0.5))
  jumps(undefined, 'when another song starts during a drag')

  screen.show({ playback: { state: 'playing', song, position: 60 } })
  bar.focus()
  // A window behind the others, as in the CI, gives the focus without telling the page.
  if (!document.hasFocus()) bar.dispatchEvent(new FocusEvent('focusin', { bubbles: true }))
  const said = () => [bar.getAttribute('aria-valuenow'), bar.getAttribute('aria-valuetext')].join(', ')
  const before = said()
  screen.show({ playback: { ...playback(), position: 63 } })
  expect(said() === before, `with the focus on the bar, a screen reader still reads "${before}" 3 s later`, said())
  for (const [key, wanted] of [['ArrowRight', 68], ['ArrowLeft', 63], ['End', 235], ['ArrowRight', 235], ['Home', 0]] as const) {
    press(key)
    jumps(wanted, `pressing ${key} on the bar`)
    await pass(20)
    expect(near(Number(bar.getAttribute('aria-valuenow')), wanted), `after ${key}, aria-valuenow is ${wanted}`, said())
  }
  screen.show(scenes.mixing.state)
  pointer('pointerdown', at(0.5))
  pointer('pointerup', at(0.5))
  press('ArrowRight')
  jumps(undefined, 'clicking and pressing ArrowRight on the bar while the songs change')
  screen.close()
}

async function testDrag(expect: Expect) {
  const screen = open(manySongs(4))
  const ids = screen.state.queue.map(({ id }) => id)
  const row = (id: string) => screen.place.querySelector(`li[data-song="${id}"]`)!
  const top = (id: string) => row(id).getBoundingClientRect().top
  const places = ids.map(top), step = places[1] - places[0]
  const middle = (element: Element) => {
    const { left, width, top, height } = element.getBoundingClientRect()
    return { x: left + width / 2, y: top + height / 2 }
  }
  const down = ({ x, y }: Point, by: number) => ({ x, y: y + by })
  /** Each number is where a song is, counted in rows from the first place. */
  function placed(wanted: number[], when: string, gap = 1) {
    const now = ids.map(top)
    expect(now.every((y, i) => Math.abs(y - places[0] - wanted[i] * step) <= gap), `${when}, the songs are at rows ${wanted.join(', ')}`,
      now.map(y => ((y - places[0]) / step).toFixed(2)).join(', '))
  }
  function asks(wanted: RoomAction[], when: string) {
    const asked = JSON.stringify(screen.asked())
    expect(asked === JSON.stringify(wanted), `${when}, the screen asks for ${JSON.stringify(wanted)}`, asked)
  }
  function nothing(when: string) {
    placed([0, 1, 2, 3], when)
    asks([], when)
    const held = screen.place.querySelectorAll('[aria-pressed="true"]').length
    expect(!held, `${when}, no song is being moved`, held)
  }
  // In a real page these come from the system, which some machines of the CI set to less motion.
  const motion = (value: string) => document.documentElement.style.setProperty('--motion-fast', value)

  const name = middle(row(ids[0]).querySelector('strong')!)
  pointer('pointerdown', name)
  pointer('pointerup', name)
  await answered()
  nothing('after a click on the name of a song')

  motion('140ms ease-out')
  pointer('pointerdown', name)
  let far = 0
  for (let by = 6; by < step * 2; by += 6) {
    pointer('pointermove', down(name, by))
    await pass(5)
    far = Math.max(far, Math.abs(top(ids[0]) - places[0] - by))
  }
  expect(far <= 2, 'the row follows the pointer, at most 2 px away', far + ' px away')
  const moving = document.getAnimations().map(({ effect }) => ({
    ms: Number(effect!.getComputedTiming().endTime),
    changes: [...new Set((effect as KeyframeEffect).getKeyframes().flatMap(({ offset, computedOffset, easing, composite, ...changed }) =>
      Object.keys(changed)))].join(),
  }))
  expect(moving.length > 0 && moving.every(({ ms, changes }) => ms <= 200 && changes === 'transform'),
    'the other rows slide, in at most 200 ms and only by transform', moving)
  pointer('pointermove', down(name, step * 2))
  await settled()
  placed([2, 0, 1, 3], 'with the first song held 2 rows below', 2)
  pointer('pointerup', down(name, step * 2))
  await pass(10)
  const order = [...ids].sort((a, b) => top(a) - top(b))
  const wanted = [ids[1], ids[2], ids[0], ids[3]]
  expect(order.join() === wanted.join(), `before the engine answers, the order is already ${wanted.join()}`, order.join())
  await answered()
  await settled()
  placed([2, 0, 1, 3], 'after letting go')
  asks([{ type: 'moveSong', songId: ids[0], afterId: ids[2] }], 'letting go')

  // With less motion, everything is in its place at once. The number and the empty space also hold the row.
  motion('0s')
  screen.show(manySongs(4))
  placed([0, 1, 2, 3], 'after an undo right after the move')
  const { left, right } = row(ids[0]).getBoundingClientRect()
  for (const [part, x] of [['the edge', left + 2], ['the number', middle(row(ids[0]).querySelector('.number')!).x],
    ['the empty space', (left + right) / 2]] as const) {
    const start = { x, y: name.y }
    pointer('pointerdown', start)
    pointer('pointermove', down(start, 6))
    pointer('pointermove', down(start, step))
    await pass(20)
    placed([1, 0, 2, 3], `with less motion, holding the first song by ${part} 1 row below`, 2)
    const running = document.getAnimations().length
    expect(!running, 'with less motion, nothing slides', running + ' animations')
    press('Escape')
    pointer('pointerup', down(start, step))
    await answered()
    nothing('after Esc during a drag')
  }
  pointer('pointerdown', name)
  pointer('pointermove', down(name, step))
  pointer('pointermove', down(name, step * 2), { held: false })
  await answered()
  nothing('after the button was let go outside the window')
  pointer('pointerup', down(name, step * 2))
  pointer('pointerdown', name)
  pointer('pointermove', down(name, step))
  leaveWindow()
  pointer('pointermove', down(name, step * 2))
  await answered()
  nothing('after the window lost the focus during a drag')
  pointer('pointerup', down(name, step * 2))

  const grip = (id: string) => middle(row(id).querySelector('.grip')!)
  async function drops(songId: string, afterId: string | undefined, when: string) {
    asks([{ type: 'moveSong', songId, afterId }], when)
    await answered()
    screen.show(manySongs(4))
    nothing('after an undo of ' + when)
  }
  // Pressing the mouse takes the focus from the button, and that also ends the move with the arrows.
  for (const [i, by, after] of [[0, step, 1], [1, -step, undefined]] as const) {
    pointer('pointerdown', grip(ids[0]))
    pointer('pointerup', grip(ids[0]))
    const start = middle(row(ids[i]).querySelector('strong')!)
    pointer('pointerdown', start)
    pointer('pointermove', down(start, by))
    pointer('pointerup', down(start, by))
    await drops(ids[i], after && ids[after], `dragging song ${i + 1} right after a click on the Mover button of song 1`)
  }
  for (const place of [grip(ids[0]), name]) {
    pointer('pointerdown', place)
    pointer('pointerup', place)
  }
  await answered()
  nothing('after a click on Mover and another on the name')
  pointer('pointerdown', grip(ids[0]))
  pointer('pointerup', grip(ids[0]))
  press('ArrowDown')
  await pass(20)
  pointer('pointerdown', grip(ids[0]))
  pointer('pointerup', grip(ids[0]))
  await drops(ids[0], ids[1], 'clicking Mover again after an arrow')

  const first = grip(ids[0]), last = grip(ids[3])
  pointer('pointerdown', first)
  pointer('pointermove', down(first, step))
  await pass(20)
  pointer('pointerdown', last, { pen: true })
  pointer('pointermove', down(last, -step), { pen: true })
  await pass(20)
  placed([1, 0, 2, 3], 'with the first song held 1 row below and a pen on another Mover button', 2)
  pointer('pointerup', last, { pen: true })
  asks([], 'letting go a pen while the mouse holds a song')
  pointer('pointerup', down(first, step))
  await drops(ids[0], ids[1], 'letting the mouse go after the pen')

  // The first song starts to play, so the others go up while the pointer stays where the second one was.
  const second = middle(row(ids[1]).querySelector('strong')!)
  pointer('pointerdown', second)
  pointer('pointermove', down(second, 6))
  await pass(20)
  screen.show({ queue: screen.state.queue.slice(1) })
  pointer('pointerup', down(second, 6))
  await drops(ids[1], ids[2], 'letting go without moving the mouse after the song above left the queue')

  const remove = middle(row(ids[0]).querySelector('[data-remove]')!)
  pointer('pointerdown', remove)
  pointer('pointermove', down(remove, step))
  nothing('dragging the Remover button')
  pointer('pointerup', down(remove, step))
  screen.show({ queue: screen.state.queue.map((song, i) => i ? song : { ...song, blocked: 'A troca já vai começar.' }) })
  const blocked = middle(row(ids[0]).querySelector('strong')!), was = ids.map(top).join()
  pointer('pointerdown', blocked)
  pointer('pointermove', down(blocked, step))
  expect(ids.map(top).join() === was, `dragging a blocked song leaves the rows at ${was}`, ids.map(top).join())
  pointer('pointerup', down(blocked, step))
  asks([], 'dragging a blocked song')

  screen.show(manySongs(1))
  pointer('pointerdown', name)
  pointer('pointermove', down(name, step))
  screen.show({ queue: [] })
  pointer('pointerup', down(name, step))
  asks([], 'when the only song starts to play during its drag')
  const words = screen.place.innerText
  expect(words.includes('A fila está vazia'), 'the screen goes on when the only song starts to play during its drag', words || 'an empty page')
  document.documentElement.style.removeProperty('--motion-fast')
  screen.close()
}

async function testRing(expect: Expect) {
  // Each row reads the name of its song when it is drawn. The first one is not counted: the player shows it too.
  let drawn = 0
  const { queue, ...rest } = manySongs(100)
  const watched = queue.map((song, i) => i ? { ...song, get name() { ++drawn; return song.name } } : song)
  const song = (change: object) => ({ queue: watched.map((song, i) => i === 50 ? { ...queue[i], ...change } : song) })
  const screen = open({ ...rest, ...song({ reading: { progress: 0.4 } }) })
  expect(drawn >= 98, 'the test counts the rows that are drawn', drawn)
  drawn = 0
  screen.show(song({ reading: { progress: 0.5 } }))
  expect(!drawn, 'the progress of one song draws no other row', drawn)

  const row = () => screen.place.querySelector(`li[data-song="${queue[50].id}"]`)!
  const turning = () => document.getAnimations().filter(({ effect }) =>
    effect instanceof KeyframeEffect && !!effect.target && row().contains(effect.target)).length
  // In a real page this comes from the system, which some machines of the CI set to less motion.
  const { style } = document.documentElement
  style.setProperty('--motion-turn', '1s linear infinite')
  screen.show(song({ reading: {} }))
  expect(turning() === 1, 'the ring turns while a file without a known length is read', turning() + ' animations')
  style.setProperty('--motion-turn', '0s')
  expect(!turning(), 'the ring does not turn with less motion', turning() + ' animations')
  style.removeProperty('--motion-turn')

  const places = () => ['', 'strong', '.grip'].map(part => {
    const { left, top, height } = (part ? row().querySelector(part)! : row()).getBoundingClientRect()
    return `${part || 'row'} at ${[left, top].map(Math.round).join(', ')}, ${Math.round(height)} px high`
  }).join('; ')
  const before = places()
  screen.show(song({ ready: true }))
  expect(places() === before, `the row stays when the song is ready (${before})`, places())
  screen.close()
}

/** What went wrong, one text for each problem. `started` hears the name of each test, to know where the time goes. */
export async function testScreen(started: (name: string) => void = () => {}) {
  const wrong: string[] = []
  const tests = { bar: testBar, drag: testDrag, ring: testRing, question: testSaveQuestion }
  for (const [name, test] of Object.entries(tests)) {
    started(name)
    try {
      await test((ok, what, got) => {
        if (!ok) wrong.push(`${name} - expected: ${what}. Got: ${typeof got === 'string' ? got : JSON.stringify(got)}`)
      })
    } catch (error) { wrong.push(`${name} - stopped by ${error}`) }
  }
  started('done')
  return wrong
}
