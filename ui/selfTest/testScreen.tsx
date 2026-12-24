// Tries the Sala screen in a real page, where things have a place, a focus and animations. The self-test program runs it
// in the window of the app, and scenes.html?testar in any browser. The engine here is false: it only does what is asked.
import { flushSync } from 'react-dom'
import { createRoot } from 'react-dom/client'
import { Room } from '../room/Room'
import { preview } from '../room/rules'
import { manySongs } from '../room/scenes'
import type { RoomAction, RoomState } from '../room/state'

/** `what` says what should happen, and `got` what happened instead. Someone reads both in a log, without the screen. */
type Expect = (ok: boolean, what: string, got: unknown) => void
type Point = { x: number, y: number }

const pass = (ms: number) => new Promise(done => setTimeout(done, ms))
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
function pointer(type: 'pointerdown' | 'pointermove' | 'pointerup', { x, y }: Point) {
  const at = document.elementFromPoint(x, y) ?? document.body
  const where = { bubbles: true, cancelable: true, clientX: x, clientY: y }
  at.dispatchEvent(new PointerEvent(type, { ...where, pointerId: 1, pointerType: 'mouse', isPrimary: true,
    button: type === 'pointermove' ? -1 : 0, buttons: type === 'pointerup' ? 0 : 1 }))
  if (type === 'pointerdown') pressed = at
  if (type !== 'pointerup') return
  // The browser clicks on what holds both ends.
  let both = pressed
  while (both && !both.contains(at)) both = both.parentElement ?? undefined
  both?.dispatchEvent(new MouseEvent('click', { ...where, detail: 1 }))
}
const press = (key: string) =>
  (document.activeElement ?? document.body).dispatchEvent(new KeyboardEvent('keydown', { key, bubbles: true, cancelable: true }))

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

/** What went wrong, one text for each problem. `started` hears the name of each test, to know where the time goes. */
export async function testScreen(started: (name: string) => void = () => {}) {
  const wrong: string[] = []
  for (const [name, test] of Object.entries({ drag: testDrag })) {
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
