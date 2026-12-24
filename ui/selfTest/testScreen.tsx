// Tries the Sala screen in a real page, where things have a place, a focus and animations. The self-test program runs it
// in the window of the app, and scenes.html?testar in any browser. The engine here is false: it only does what is asked.
import { flushSync } from 'react-dom'
import { createRoot } from 'react-dom/client'
import { Room } from '../room/Room'
import { manySongs, scenes } from '../room/scenes'
import type { RoomAction, RoomState } from '../room/state'
import { clock } from '../room/texts'
import { testSaveQuestion } from './testSaveQuestion'

/** `what` says what should happen, and `got` what happened instead. Someone reads both in a log, without the screen. */
type Expect = (ok: boolean, what: string, got: unknown) => void
type Point = { x: number, y: number }

const pass = (ms: number) => new Promise(done => setTimeout(done, ms))
const near = (value: number | undefined, wanted: number) => value !== undefined && Math.abs(value - wanted) <= 1

function open(first: RoomState) {
  let state = first
  const place = document.body.appendChild(document.createElement('div'))
  const root = createRoot(place)
  const actions: RoomAction[] = []
  function act(action: RoomAction) {
    actions.push(action)
    const { playback } = state
    if (action.type === 'seek' && playback) show({ playback: { ...playback, position: action.seconds } })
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

function pointer(type: 'pointerdown' | 'pointermove' | 'pointerup', { x, y }: Point) {
  const at = document.elementFromPoint(x, y) ?? document.body
  at.dispatchEvent(new PointerEvent(type, { bubbles: true, cancelable: true, clientX: x, clientY: y, pointerId: 1,
    pointerType: 'mouse', isPrimary: true, button: type === 'pointermove' ? -1 : 0, buttons: type === 'pointerup' ? 0 : 1 }))
}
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
  for (const [name, test] of Object.entries({ bar: testBar, ring: testRing, question: testSaveQuestion })) {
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
