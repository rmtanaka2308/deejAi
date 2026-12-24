// Tries the Sala screen in a real page, where things have a place, a focus and animations. The self-test program runs it
// in the window of the app, and scenes.html?testar in any browser. The engine here is false: it only does what is asked.
import { flushSync } from 'react-dom'
import { createRoot } from 'react-dom/client'
import { Room } from '../room/Room'
import { preview } from '../room/rules'
import { manySongs, scenes } from '../room/scenes'
import type { RoomAction, RoomState } from '../room/state'

type Expect = (ok: boolean, what: string) => void
type Point = { x: number, y: number }

const pass = (ms: number) => new Promise(done => setTimeout(done, ms))
/** Longer than the engine takes to answer below. */
const answered = () => pass(60)
const settled = () => Promise.race([pass(1000), Promise.allSettled(document.getAnimations().map(a => a.finished))])
const near = (value: number | undefined, wanted: number, gap: number) => value !== undefined && Math.abs(value - wanted) <= gap

function open(first: RoomState) {
  let state = first
  const place = document.body.appendChild(document.createElement('div'))
  const root = createRoot(place)
  const actions: RoomAction[] = []
  function act(action: RoomAction) {
    actions.push(action)
    const { playback, queue } = state
    if (action.type === 'moveSong') setTimeout(() => show({ queue: preview(queue, action).songs }), 30)
    if (action.type === 'seek' && playback) setTimeout(() => show({ playback: { ...playback, position: action.seconds } }), 30)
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
function click(point: Point) {
  pointer('pointerdown', point)
  pointer('pointerup', point)
}
const press = (key: string) =>
  (document.activeElement ?? document.body).dispatchEvent(new KeyboardEvent('keydown', { key, bubbles: true, cancelable: true }))

async function testBar(expect: Expect) {
  // Maré, at 144 of 240 seconds.
  const screen = open(scenes.playing.state)
  const bar = () => screen.place.querySelector<HTMLElement>('[role="slider"]')!
  if (!bar()) {
    expect(false, 'the bar of the song is not a slider')
    return screen.close()
  }
  const { left, width, top, height } = bar().getBoundingClientRect()
  const at = (part: number) => ({ x: left + width * part, y: top + height / 2 })
  // The first time in the player, wherever it is. The second one is the length of the song.
  const clock = () => {
    const times = screen.place.querySelector<HTMLElement>('[aria-label="Reprodução"]')!.innerText.match(/\d+:\d\d/g)
    if (times?.length !== 2) return
    const [minutes, seconds] = times[0].split(':').map(Number)
    return minutes * 60 + seconds
  }
  const playback = () => screen.state.playback!
  function jumps(wanted: number[], what: string) {
    const asked = screen.asked()
    expect(asked.length === wanted.length && asked.every((action, i) =>
      action.type === 'seek' && action.songId === 'mare' && near(action.seconds, wanted[i], 1)),
    `${what}: wanted ${wanted.join(' and ') || 'nothing'}, asked ${JSON.stringify(asked)}`)
  }

  pointer('pointerdown', at(0.25))
  await pass(20)
  expect(near(clock(), 60, 1), 'pressing the bar does not show the new point in the clock')
  pointer('pointermove', at(0.5))
  // The music goes on during the drag.
  screen.show({ playback: { ...playback(), position: 146 } })
  await pass(20)
  expect(near(clock(), 120, 1), 'the clock leaves the chosen point when the music goes on')
  pointer('pointermove', at(0.75))
  jumps([], 'before letting go')
  pointer('pointerup', at(0.75))
  jumps([180], 'letting go')
  await answered()
  screen.show({ playback: { ...playback(), state: 'paused' } })
  click(at(0.1))
  jumps([24], 'a click while paused')
  await answered()

  pointer('pointerdown', at(0.5))
  press('Escape')
  pointer('pointerup', at(0.5))
  jumps([], 'Esc during a drag')
  pointer('pointerdown', at(0.5))
  const { song } = playback()
  screen.show({ playback: { ...playback(), song: { ...song, id: 'other' } } })
  pointer('pointerup', at(0.5))
  jumps([], 'another song started during the drag')

  screen.show({ playback: { state: 'playing', song, position: 60 } })
  bar().focus()
  const said = () => bar().getAttribute('aria-valuenow') + ' ' + bar().getAttribute('aria-valuetext')
  const before = said()
  screen.show({ playback: { ...playback(), position: 63 } })
  expect(said() === before, 'a screen reader on the bar hears the time all the time')
  for (const [key, wanted] of [['ArrowRight', 68], ['ArrowLeft', 63], ['End', 235], ['ArrowRight', 235], ['Home', 0]] as const) {
    press(key)
    jumps([wanted], key)
    await answered()
    expect(near(Number(bar().getAttribute('aria-valuenow')), wanted, 1), key + ' does not tell the new point')
  }
  screen.show(scenes.mixing.state)
  click(at(0.5))
  press('ArrowRight')
  expect(!screen.asked().length, 'the bar moves during a change of songs')
  screen.close()
}

async function testDrag(expect: Expect) {
  const screen = open(manySongs(4))
  const ids = screen.state.queue.map(({ id }) => id)
  const row = (id: string) => screen.place.querySelector(`li[data-song="${id}"]`)!
  const top = (id: string) => row(id).getBoundingClientRect().top
  const places = ids.map(top), step = places[1] - places[0]
  const inPlaces = (order: string[]) => order.every((id, i) => near(top(id), places[i], 1))
  const middle = (element: Element) => {
    const { left, width, top, height } = element.getBoundingClientRect()
    return { x: left + width / 2, y: top + height / 2 }
  }
  const down = ({ x, y }: Point, by: number) => ({ x, y: y + by })
  const nothing = (what: string) =>
    expect(inPlaces(ids) && !screen.asked().length && !screen.place.querySelector('[aria-pressed="true"]'), what)
  // In a real page these come from the system, which some machines of the CI set to less motion.
  const motion = (value: string) => document.documentElement.style.setProperty('--motion-fast', value)

  const name = middle(row(ids[0]).querySelector('strong')!)
  click(name)
  await answered()
  nothing('a click on a row does something')

  motion('140ms ease-out')
  pointer('pointerdown', name)
  let follows = true
  for (let by = 6; by < step * 2; by += 6) {
    pointer('pointermove', down(name, by))
    await pass(5)
    follows &&= near(top(ids[0]), places[0] + by, 2)
  }
  expect(follows, 'the row does not follow the pointer')
  const moving = document.getAnimations()
  expect(moving.length > 0, 'the other rows do not slide')
  expect(moving.every(({ effect }) => Number(effect!.getComputedTiming().endTime) <= 200 && (effect as KeyframeEffect).getKeyframes()
    .every(({ offset, computedOffset, easing, composite, ...changed }) => Object.keys(changed).join() === 'transform')),
  'something other than a short transform is animated')
  pointer('pointermove', down(name, step * 2))
  await settled()
  expect(near(top(ids[1]), places[0], 1) && near(top(ids[2]), places[1], 1) && near(top(ids[3]), places[3], 1),
    'the other rows do not make room')
  pointer('pointerup', down(name, step * 2))
  await pass(10)
  const order = [ids[1], ids[2], ids[0], ids[3]]
  expect(order.every((id, i) => !i || top(id) > top(order[i - 1])), 'the row goes back while the engine answers')
  await answered()
  await settled()
  expect(inPlaces(order), 'the rows do not end in their places')
  const asked = JSON.stringify(screen.asked())
  expect(asked === JSON.stringify([{ type: 'moveSong', songId: ids[0], afterId: ids[2] }]), 'letting go asked ' + asked)

  // With less motion, everything is in its place at once. The number and the empty space also hold the row.
  screen.show(manySongs(4))
  motion('0s')
  const { left, right } = row(ids[0]).getBoundingClientRect()
  for (const x of [left + 2, middle(row(ids[0]).querySelector('.number')!).x, (left + right) / 2]) {
    const start = { x, y: name.y }
    pointer('pointerdown', start)
    pointer('pointermove', down(start, 6))
    pointer('pointermove', down(start, step))
    await pass(20)
    expect(!document.getAnimations().length && near(top(ids[1]), places[0], 1) && near(top(ids[0]), places[1], 2),
      `with less motion, a row held ${Math.round(x - left)} px from its start does not change places at once`)
    press('Escape')
    pointer('pointerup', down(start, step))
    await answered()
    nothing('Esc does not give up the drag')
  }
  const remove = middle(row(ids[0]).querySelector('[data-remove]')!)
  pointer('pointerdown', remove)
  pointer('pointermove', down(remove, step))
  nothing('a button drags the row')
  pointer('pointerup', down(remove, step))
  screen.show({ queue: screen.state.queue.map((song, i) => i ? song : { ...song, blocked: 'A troca já vai começar.' }) })
  const blocked = middle(row(ids[0]).querySelector('strong')!), was = ids.map(top)
  pointer('pointerdown', blocked)
  pointer('pointermove', down(blocked, step))
  expect(ids.every((id, i) => top(id) === was[i]), 'a blocked row moves')
  pointer('pointerup', down(blocked, step))
  expect(!screen.asked().length, 'a blocked row asks for a move')
  document.documentElement.style.removeProperty('--motion-fast')
  screen.close()
}

async function testRing(expect: Expect) {
  // Each row reads the name of its song when it is drawn.
  let drawn = 0
  const { queue, ...rest } = manySongs(100)
  const watched = queue.map(song => ({ ...song, get name() { ++drawn; return song.name } }))
  const reading = (change: object) => ({ queue: watched.map((song, i) => i === 50 ? { ...queue[i], ...change } : song) })
  const screen = open({ ...rest, ...reading({ progress: 0.4 }) })
  expect(drawn > 0, 'the rows were not counted')
  drawn = 0
  screen.show(reading({ progress: 0.5 }))
  expect(!drawn, `the progress of one song draws ${drawn} others`)
  const look = () => {
    const row = screen.place.querySelector(`li[data-song="${queue[50].id}"]`)!
    return [row, row.querySelector('strong')!, row.querySelector('.grip')!].map(element => {
      const { left, top, height } = element.getBoundingClientRect()
      return [left, top, height].map(Math.round).join()
    }).join(' ')
  }
  const before = look()
  screen.show(reading({ ready: true }))
  expect(look() === before, 'the row jumps when the song is ready')
  screen.close()
}

/** What went wrong, in words for programmers. */
export async function testScreen() {
  const wrong: string[] = []
  for (const [name, test] of Object.entries({ bar: testBar, drag: testDrag, ring: testRing }))
    try {
      await test((ok, what) => { if (!ok) wrong.push(`${name}: ${what}`) })
    } catch (error) { wrong.push(`${name}: ${error}`) }
  return wrong
}
