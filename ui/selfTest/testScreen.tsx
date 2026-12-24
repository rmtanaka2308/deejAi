// Tries the Sala screen in a real page, where things have a place, a focus and animations. The self-test program runs it
// in the window of the app, and scenes.html?testar in any browser. The engine here is false: it only does what is asked.
import { useEffect, useLayoutEffect } from 'react'
import { flushSync } from 'react-dom'
import { createRoot } from 'react-dom/client'
import { Room } from '../room/Room'
import { preview } from '../room/rules'
import { manySongs, scenes } from '../room/scenes'
import type { QueuedSong, RoomAction, RoomState } from '../room/state'
import { clock } from '../room/texts'
import { testPlayed } from './testPlayed'
import { testSaveQuestion } from './testSaveQuestion'

/** `what` says what should happen, and `got` what happened instead. Someone reads both in a log, without the screen. */
export type Expect = (ok: boolean, what: string, got: unknown) => void
export type Point = { x: number, y: number }

export const pass = (ms: number) => new Promise(done => setTimeout(done, ms))
const near = (value: number | undefined, wanted: number) => value !== undefined && Math.abs(value - wanted) <= 1
/** The engine below takes 10 ms to put a moved song in its place. */
const answered = () => pass(25)

/**
 * What a person does while React draws: `drawn` when the page has just changed, and `settled` after the effects that
 * React leaves for later. A slow computer opens this gap by itself, sometimes.
 */
type Meanwhile = { drawn?: () => void, settled?: () => void }
function Meanwhile({ drawn, settled }: Meanwhile) {
  useLayoutEffect(() => { drawn?.() }, [drawn])
  useEffect(() => { settled?.() }, [settled])
  return null
}

export function open(first: RoomState) {
  let state = first
  const place = document.body.appendChild(document.createElement('div'))
  // As in the app, where the Sala is all there is in the window. The page of the self-test has a few words over it.
  Object.assign(place.style, { position: 'fixed', inset: '0' })
  const root = createRoot(place)
  const actions: RoomAction[] = []
  function act(action: RoomAction) {
    actions.push(action)
    const { playback } = state
    if (action.type === 'seek' && playback) show({ playback: { ...playback, position: action.seconds } })
    if (action.type === 'moveSong') setTimeout(() => show({ queue: preview(state.queue, action).songs }), 10)
  }
  function show(change: Partial<RoomState>, meanwhile?: Meanwhile) {
    state = { ...state, ...change }
    // After the Sala, because the effects run in this order.
    flushSync(() => root.render(<><Room state={state} act={act} /><Meanwhile {...meanwhile} /></>))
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
const pointers = { mouse: 1, pen: 2, touch: 3 }
/** Without `held` in a move, the button was let go where the page could not see it: another window or a system menu. */
export function pointer(
  type: 'pointerdown' | 'pointermove' | 'pointerup', { x, y }: Point,
  { held = type !== 'pointerup', by = 'mouse' }: { held?: boolean, by?: keyof typeof pointers } = {},
) {
  const at = document.elementFromPoint(x, y) ?? document.body
  const where = { bubbles: true, cancelable: true, clientX: x, clientY: y }
  at.dispatchEvent(new PointerEvent(type, { ...where, pointerId: pointers[by], pointerType: by,
    isPrimary: true, button: type === 'pointermove' ? -1 : 0, buttons: Number(held) }))
  if (type === 'pointerdown') {
    pressed = at
    // A click does not scroll the page to show the whole element, as the keys do.
    focusOn(at.closest<HTMLElement>('button, [tabindex]'), { preventScroll: true })
  }
  if (type !== 'pointerup') return
  // The browser clicks on what holds both ends.
  let both = pressed
  while (both && !both.contains(at)) both = both.parentElement ?? undefined
  both?.dispatchEvent(new MouseEvent('click', { ...where, detail: 1 }))
}
/** The browser does this right after a pointerdown, and what had the focus loses it. */
function focusOn(next: HTMLElement | null, options?: FocusOptions) {
  const last = document.activeElement as HTMLElement
  if (last === (next ?? document.body)) return
  if (next) next.focus(options)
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
  // In the middle of a second. At its start, the smallest rounding of the width would show the one before.
  const at = (part: number) => ({ x: left + width * (part + 0.5 / 240), y: top + height / 2 })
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
  pointer('pointerdown', at(0.25), { by: 'pen' })
  pointer('pointermove', at(0.3), { by: 'pen' })
  await pass(20)
  shows(120, 'with the mouse held at 50% and a pen on the bar')
  pointer('pointerup', at(0.3), { by: 'pen' })
  jumps(undefined, 'letting go a pen while the mouse is held')
  pointer('pointerup', at(0.5))
  jumps(120, 'letting the mouse go at 50% after the pen')
  pointer('pointerdown', at(0.5))
  const { song } = playback()
  screen.show({ playback: { ...playback(), song: { ...song, id: 'other' } } })
  pointer('pointerup', at(0.5))
  jumps(undefined, 'when another song starts during a drag')
  screen.show({ playback: { ...playback(), song } })
  pointer('pointerdown', at(0.5))
  screen.show({ playback: { ...playback(), song: { ...song, id: 'other' } } },
    { drawn: () => pointer('pointerup', at(0.5)) })
  jumps(undefined, 'letting the mouse go as soon as another song is on the screen')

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
  const songs = screen.state.queue, ids = songs.map(({ id }) => id)
  const row = (id: string) => screen.place.querySelector(`li[data-song="${id}"]`)!
  /** What scrolls with the songs. */
  function scroller() {
    let part = row(ids[0]).parentElement!
    while (!/auto|scroll/.test(getComputedStyle(part).overflowY)) part = part.parentElement!
    return part
  }
  const middle = (element: Element) => {
    const { left, width, top, height } = element.getBoundingClientRect()
    return { x: left + width / 2, y: top + height / 2 }
  }
  const lost = { x: NaN, y: NaN }
  /** Where a person sees something of a song. A copy that is hidden, only to keep the place, is not seen. */
  function sees(what: (song: QueuedSong) => (element: Element) => boolean, id: string) {
    const found = [...screen.place.querySelectorAll('strong, button')].filter(what(songs[ids.indexOf(id)]))
      .filter(element => element.checkVisibility({ opacityProperty: true, visibilityProperty: true }))
    return found.length === 1 ? middle(found[0]) : lost
  }
  const name = (id: string) => sees(song => element => element.matches('strong') && element.textContent === song.name, id)
  const button = (id: string) => sees(song => element => element.ariaLabel === 'Remover ' + song.name, id)
  const home = ids.map(name), step = home[1].y - home[0].y
  const { x } = home[0]
  /** The point of the page where the name of a song would be in that row, counted from 0. */
  const at = (place: number, right = 0) => ({ x: x + right, y: home[0].y + place * step })
  const header = middle(screen.place.querySelector('header .brand, .room-header .brand')!)
  const player = { x: innerWidth * 0.6, y: middle(screen.place.querySelector('[aria-label="Reprodução"] h2')!).y }
  const covered = ({ x, y }: Point) => !document.elementFromPoint(x, y)?.closest('header, .room-header')

  const soon = async (ok: () => boolean) => { for (let i = 0; i < 50 && !ok(); ++i) await pass(10) }
  function misplaced(wanted: (number | undefined)[], gap: number) {
    const now = ids.map(name)
    return now.every((is, i) => wanted[i] === undefined
      || Math.abs(is.y - at(wanted[i]).y) <= gap && Math.abs(is.x - home[i].x) <= gap) ? '' : now.map(({ x, y }, i) =>
      `${((y - home[0].y) / step).toFixed(2)}${Math.abs(x - home[i].x) > gap ? ` and ${Math.round(x - home[i].x)} px to the side` : ''}`).join(', ')
  }
  /** Each number is the row where a song is seen. The one in the hand has none. */
  async function placed(wanted: (number | undefined)[], when: string, { atOnce = false } = {}) {
    if (atOnce) await pass(20)
    else await soon(() => !misplaced(wanted, 1))
    const wrong = misplaced(wanted, 1)
    expect(!wrong, `${when}, the songs are at rows ${wanted.map(row => row ?? 'any').join(', ')}`, wrong)
  }
  function asks(wanted: RoomAction[], when: string) {
    const asked = JSON.stringify(screen.asked())
    expect(asked === JSON.stringify(wanted), `${when}, the screen asks for ${JSON.stringify(wanted)}`, asked)
  }
  /** Everything as it was, and nothing in the way of the next click. */
  async function rest(when: string, atOnce = false) {
    await placed([0, 1, 2, 3], when, { atOnce })
    await soon(() => !covered(header))
    await answered()
    asks([], when)
    expect(!covered(header) && !screen.place.innerText.includes('Enter confirma'), `${when}, no song is being moved`,
      covered(header) ? 'something over the page' : 'the help of the arrows')
  }
  async function drops(songId: string, after: number | undefined, when: string) {
    await answered()
    asks([{ type: 'moveSong', songId, afterId: after === undefined ? after : ids[after] }], when)
    screen.show(manySongs(4))
    await rest('after an undo of ' + when)
  }
  // In a real page these come from the system, which some machines of the CI set to less motion.
  const { style } = document.documentElement
  function motion(on: boolean) {
    style.setProperty('--motion-fast', on ? '140ms ease-out' : '0s')
    style.setProperty('--motion-settle', on ? '320ms ease-out' : '0s')
  }
  const slides = () => document.getAnimations().map(({ effect }) => {
    const frames = (effect as KeyframeEffect).getKeyframes()
    const [from, to] = [frames[0], frames.at(-1)!].map(({ transform }) => new DOMMatrix(String(transform ?? 'none')))
    return {
      ms: Number(effect!.getComputedTiming().endTime), x: Math.round(to.e - from.e), y: Math.round(to.f - from.f),
      changes: [...new Set(frames.flatMap(({ offset, computedOffset, easing, composite, ...changed }) => Object.keys(changed)))].join(),
    }
  })
  let hand = lost
  function go(to: Point, options?: Parameters<typeof pointer>[2]) {
    for (let i = 1; i <= 4; ++i)
      pointer('pointermove', { x: hand.x + (to.x - hand.x) * i / 4, y: hand.y + (to.y - hand.y) * i / 4 }, options)
    hand = to
  }
  function take(from: Point, options?: Parameters<typeof pointer>[2]) {
    hand = from
    pointer('pointerdown', from, options)
  }
  const drop = (options?: Parameters<typeof pointer>[2]) => pointer('pointerup', hand, options)
  /** Taken by the name, so the name stays under the mouse. */
  async function inHand(id: string, where: string) {
    const far = () => Math.round(Math.max(Math.abs(name(id).x - hand.x), Math.abs(name(id).y - hand.y)))
    await soon(() => far() <= 2)
    expect(far() <= 2, `the song is under the mouse over ${where}, at most 2 px away`, far() + ' px away')
  }

  expect(!screen.place.innerText.includes('Mover'), 'the rows have no Mover button', 'one')
  motion(true)
  let calm = screen.place.innerHTML
  take(at(0))
  await pass(50)
  expect(screen.place.innerHTML === calm, 'a quick click changes nothing while the mouse is pressed', 'another page')
  drop()
  await rest('after a click on the name of a song')

  // Everywhere on the screen.
  const sizes = () => [document.documentElement, screen.place.querySelector('.room')!, scroller()]
    .map(({ scrollWidth, scrollHeight }) => scrollWidth + ' x ' + scrollHeight).join(', ')
  const size = sizes(), width = button(ids[0]).x - x
  take(at(0))
  for (const [where, to] of [['the header', header], ['the player', player],
    ['the corner of the window', { x: innerWidth - 4, y: innerHeight - 4 }]] as const) {
    go(to)
    await inHand(ids[0], where)
    const wide = button(ids[0]).x - name(ids[0]).x
    expect(near(wide, width), `the song keeps its width of ${Math.round(width)} px over ${where}`, wide)
    if (where !== 'the header') continue
    expect(covered(header), 'the song is over the header', 'the header on top')
    await placed([undefined, 1, 2, 3], 'with the song over the header')
  }
  expect(sizes() === size, `a song in the corner adds no scroll bar (${size})`, sizes())
  go(at(2, 200))
  await soon(() => slides().length > 0)
  const moving = slides()
  expect(moving.length > 0 && moving.every(({ ms, changes }) => ms <= 200 && changes === 'transform'),
    'the other rows slide, in at most 200 ms and only by transform', moving)
  await placed([undefined, 0, 1, 3], 'with the first song over the third row')

  // Where it can, and where it cannot.
  async function lands(when: string) {
    const landing = () => slides().filter(({ x, y }) => Math.abs(x) > 50 && Math.abs(y) > 5)
    await soon(() => landing().length > 0)
    const [slide] = landing()
    expect(slide?.changes === 'transform' && slide.ms >= 140 && slide.ms <= 500,
      `${when}, the song slides both down or up and to the side, in 140 to 500 ms and only by transform`, slide ?? slides())
  }
  go(at(1.8, 200))
  drop()
  await lands('letting go between two songs')
  await placed([2, 0, 1, 3], 'after letting go between two songs')
  await drops(ids[0], 2, 'letting go between two songs')
  take(at(2))
  go(player)
  await inHand(ids[2], 'the player')
  await placed([0, 1, undefined, 3], 'with the third song over the player')
  drop()
  await lands('letting go over the player')
  await rest('after letting go over the player')
  take(at(0))
  go(at(1, 200))
  drop()
  await pass(20)
  take(at(3))
  go(header)
  await pass(50)
  await inHand(ids[3], 'the header, taken while another one still slides to its place')
  drop()
  await drops(ids[0], 1, 'letting go right before taking another song')

  // With less motion, everything is in its place at once.
  motion(false)
  take(at(0))
  go(at(1, 100))
  await placed([undefined, 0, 2, 3], 'with less motion and the first song over the second row', { atOnce: true })
  drop()
  await placed([1, 0, 2, 3], 'with less motion, after letting go', { atOnce: true })
  await drops(ids[0], 1, 'letting go with less motion')
  take(at(0))
  go(at(2))
  go(header)
  drop()
  await rest('with less motion, after letting go over the header', true)
  expect(!slides().length, 'with less motion, nothing slides', slides())

  // Nothing goes before a song whose change is about to start.
  const late = songs.map((song, i) => i ? song : { ...song, blocked: 'A troca já vai começar.' })
  screen.show({ queue: late })
  // Its reason makes it taller.
  const below = home.map((_, i) => name(ids[i]).y)
  const inOrder = () => ids.every((id, i) => Math.abs(name(id).y - below[i]) <= 1 && Math.abs(name(id).x - home[i].x) <= 1)
  take({ x, y: below[2] })
  go({ x, y: below[0] - 2 })
  await pass(20)
  expect(Math.abs(name(ids[1]).y - below[1]) <= 1, 'with a song over the blocked one, no space opens', name(ids[1]).y - below[1])
  drop()
  await answered()
  asks([], 'letting go over the blocked song')
  expect(inOrder(), 'letting go over the blocked song, everything goes back', ids.map(id => name(id).y - below[ids.indexOf(id)]))
  take({ x, y: below[2] })
  go({ x, y: below[1] })
  drop()
  await answered()
  asks([{ type: 'moveSong', songId: ids[2], afterId: ids[0] }], 'letting go right after the blocked song')
  screen.show({ queue: late })
  take({ x, y: below[0] })
  go(header)
  await pass(20)
  expect(inOrder(), 'a blocked song cannot be taken', name(ids[0]))
  drop()
  screen.show(manySongs(4))
  await rest('after dragging a blocked song')

  // Giving up, also far from the list.
  for (const [how, giveUp] of [
    ['Esc', () => press('Escape')], ['the window lost the focus', leaveWindow],
    ['the button was let go outside the window', () => pointer('pointermove', header, { held: false })],
    ['the song was blocked', () => screen.show({ queue: songs.map((song, i) => i ? song : { ...song, blocked: '' + song.name }) })],
  ] as const) {
    take(at(0))
    go(at(2))
    go(header)
    await soon(() => covered(header))
    giveUp()
    await pass(20)
    go(at(1))
    screen.show(manySongs(4))
    await rest(`after ${how} during a drag`)
    drop()
    await rest(`after ${how} during a drag, letting go`)
  }

  // Holding still also takes the song. A finger that moves at once is scrolling the list.
  for (const by of ['mouse', 'touch'] as const) {
    calm = screen.place.innerHTML
    take(at(0), { by })
    await soon(() => screen.place.innerHTML !== calm)
    expect(screen.place.innerHTML !== calm, `holding the ${by} still for half a second shows that the song was taken`, 'the same page')
    go(at(1, 60), { by })
    await placed([undefined, 0, 2, 3], `with the song taken by a still ${by} over the second row`)
    drop({ by })
    await drops(ids[0], 1, `letting go a song taken by a still ${by}`)
    // Something else of the queue is drawn during the last step.
    calm = screen.place.innerHTML
    take(at(0), { by })
    await soon(() => screen.place.innerHTML !== calm)
    screen.show({ notices: [] }, { drawn: () => go(at(1, 60), { by }), settled: () => drop({ by }) })
    await drops(ids[0], 1, `letting go with the ${by} while the page is drawn`)
  }
  take(at(0), { by: 'touch' })
  go(at(1), { by: 'touch' })
  await pass(20)
  await placed([0, 1, 2, 3], 'with a finger that moves at once')
  drop({ by: 'touch' })
  await rest('after a finger that moved at once')

  // One pointer at a time.
  take(at(0))
  go(at(1))
  await placed([undefined, 0, 2, 3], 'with the first song in the mouse')
  pointer('pointerdown', at(3), { by: 'pen' })
  pointer('pointermove', at(2), { by: 'pen' })
  await placed([undefined, 0, 2, 3], 'with a pen on another song')
  pointer('pointerup', at(2), { by: 'pen' })
  asks([], 'letting go a pen while the mouse holds a song')
  drop()
  await drops(ids[0], 1, 'letting the mouse go after the pen')

  for (const part of ['[data-remove]', '[aria-label^="Transição"]']) {
    take(middle(row(ids[0]).querySelector(part)!))
    go(header)
    await pass(20)
    await placed([0, 1, 2, 3], `dragging ${part}`)
    drop()
    await rest(`after dragging ${part}`)
  }

  // The first song starts to play, so the others go up while the mouse stays where the second one was.
  take(at(1))
  go({ x, y: at(1).y + 6 })
  await pass(20)
  screen.show({ queue: screen.state.queue.slice(1) })
  drop()
  await drops(ids[1], 2, 'letting go without moving the mouse after the song above left the queue')
  screen.show(manySongs(1))
  take(at(0))
  go(at(1))
  screen.show({ queue: [] })
  drop()
  await answered()
  asks([], 'when the only song starts to play during its drag')
  expect(!covered(header) && screen.place.innerText.includes('A fila está vazia'),
    'the screen goes on when the only song starts to play during its drag', screen.place.innerText || 'an empty page')
  screen.show(manySongs(4))
  await rest('after all that')

  // A long list may be far from where the song came from. Leaving it by mistake does not lose the place.
  screen.show(manySongs(40))
  const list = scroller(), scrolled = () => Math.round(list.scrollTop)
  // In a narrow window the words over a long list take one more line, so its first row is lower.
  const top = name(ids[0])
  take(top)
  go({ x, y: top.y + step })
  await inHand(ids[0], 'the list')
  list.scrollTop = 400
  await pass(20)
  go(header)
  await soon(() => covered(header))
  await pass(20)
  expect(scrolled() === 400, 'a song that leaves the list does not scroll it from 400 px', scrolled())
  drop()
  await soon(() => !covered(header))
  const [inside, back] = [list, row(ids[0])].map(element => element.getBoundingClientRect())
  expect(back.top >= inside.top && back.bottom <= inside.bottom, 'giving up shows the song back in its place', [scrolled(), back.top, inside.top])
  asks([], 'giving up far from where the song was')
  screen.show(manySongs(4))
  await rest('after a long list')

  // By the keys. The row itself has the focus.
  const spoken = () => screen.place.querySelector('[role="status"]')!.textContent!.trim()
  const focus = (id: string) => focusOn(row(id) as HTMLElement)
  focus(ids[0])
  expect(document.activeElement === row(ids[0]), 'a row can have the focus', document.activeElement?.tagName)
  press('ArrowDown')
  await rest('pressing an arrow on a row that was not taken')
  press(' ')
  asks([{ type: 'pause' }], 'pressing Space on a row')
  press('Enter')
  await soon(() => spoken().startsWith('Movendo'))
  expect(spoken().startsWith(`Movendo ${songs[0].name}, posição 1 de 4.`), 'Enter on a row says what is being moved', spoken())
  press('ArrowDown')
  await soon(() => spoken().includes('posição 2'))
  expect(spoken() === `${songs[0].name}, posição 2 de 4.`, 'an arrow says the new place', spoken())
  expect(document.activeElement === row(ids[0]), 'the row keeps the focus when it moves', document.activeElement?.tagName)
  press('Enter')
  await soon(() => spoken().includes('ficou'))
  expect(spoken() === `${songs[0].name} ficou na posição 2.`, 'Enter says where the song stays', spoken())
  await drops(ids[0], 1, 'Enter, an arrow and Enter on a row')
  for (const [what, giveUp] of [['Esc', () => press('Escape')], ['leaving the row', () => focus(ids[2])],
    ['a click on another song', () => { take(at(3)); drop() }]] as const) {
    focus(ids[0])
    press('Enter')
    press('ArrowDown')
    await pass(20)
    giveUp()
    await rest(`after ${what} while moving with the arrows`)
  }
  focusOn(row(ids[0]).querySelector<HTMLElement>('[data-remove]'))
  press('Enter')
  await pass(20)
  await rest('pressing Enter on the Remover button, which is not taking the song')

  style.removeProperty('--motion-fast')
  style.removeProperty('--motion-settle')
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

  const places = () => ['', 'strong', '[data-remove]'].map(part => {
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
  // Someone may be using the computer, with the mouse over this window. Only what the tests do counts.
  const listening = new AbortController()
  for (const type of ['pointermove', 'pointerdown', 'pointerup', 'pointercancel', 'mousemove', 'mousedown', 'mouseup',
    'click', 'wheel', 'keydown', 'blur'])
    addEventListener(type, event => {
      // An element loses the focus by what the tests do, and the window by what the person does.
      if (event.isTrusted && (type !== 'blur' || event.target === window)) event.stopImmediatePropagation()
    }, { capture: true, signal: listening.signal })
  const tests = { bar: testBar, drag: testDrag, ring: testRing, played: testPlayed, question: testSaveQuestion }
  for (const [name, test] of Object.entries(tests)) {
    started(name)
    try {
      await test((ok, what, got) => {
        if (!ok) wrong.push(`${name} - expected: ${what}. Got: ${typeof got === 'string' ? got : JSON.stringify(got)}`)
      })
    } catch (error) { wrong.push(`${name} - stopped by ${error}`) }
  }
  listening.abort()
  started('done')
  return wrong
}
