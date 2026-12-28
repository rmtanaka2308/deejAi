// The songs that already played, at the end of the list (#213). Part of testScreen.tsx, for the same real page.
import { scenes } from '../room/scenes'
import type { QueuedSong, RoomState, Song } from '../room/state'
import { open, pass, rgb, type Expect } from './openRoom'
import { pointer, type Point } from './testScreen'

const { playback, ...rest } = scenes.first.state
const songs: Song[] = [playback!.song, ...rest.queue]
const names = songs.map(({ name }) => name)
const queued = (song: Song): QueuedSong => ({ ...song, ready: true })

/** What the engine sends with one of the songs playing, or leaving. The one that leaves is still heard, so it did not play yet. */
const during = (now: number, leaving = false): RoomState => ({
  ...rest,
  playback: {
    state: 'playing', song: songs[now], position: 60,
    mix: leaving ? { to: songs[now + 1], transition: { type: 'crossfade', seconds: 8 }, elapsed: 4, total: 8 } : undefined,
  },
  played: now ? songs.slice(0, now) : undefined,
  queue: songs.slice(now + (leaving ? 2 : 1)).map(queued),
})

export async function testPlayed(expect: Expect) {
  const screen = open(during(0))
  /** What a person reads below the player: each song, and the line between the two parts. */
  function read() {
    const page = screen.place.innerText, spoken = screen.place.querySelector<HTMLElement>('[role="status"]')!.innerText.trim()
    return page.slice(page.indexOf('Fila ·'), page.lastIndexOf(spoken)).match(new RegExp([...names, 'Já tocaram'].join('|'), 'g')) ?? []
  }
  function reads(next: number[], played: number[], when: string) {
    const wanted = [...next.map(i => names[i]), ...played.length ? ['Já tocaram', ...played.map(i => names[i])] : []].join(', ')
    expect(read().join(', ') === wanted, `${when}, the list reads "${wanted}"`, read().join(', '))
  }
  // In a real page these come from the system, which some machines of the CI set to less motion.
  const { style } = document.documentElement
  function motion(on: boolean) {
    style.setProperty('--motion-fast', on ? '140ms ease-out' : '0s')
    style.setProperty('--motion-settle', on ? '320ms ease-out' : '0s')
  }
  motion(false)

  // A whole mix. No song disappears or shows up twice.
  reads([1, 2, 3], [], 'with the first song')
  screen.show(during(0, true))
  reads([2, 3], [], 'while the first song leaves')
  screen.show(during(1))
  reads([2, 3], [0], 'after the first change')
  screen.show({ queue: screen.state.queue.slice(0, 1) })
  reads([2], [0], 'after an undo of the last song')
  screen.show(during(1))
  reads([2, 3], [0], 'after a redo')
  screen.show(during(2))
  reads([3], [0, 1], 'after the second change')
  screen.show(during(3))
  reads([], [0, 1, 2], 'with the last song')
  screen.show(during(1))
  reads([2, 3], [0], 'going back to the second song')
  screen.show(during(0))
  reads([1, 2, 3], [], 'from the start again')

  screen.show(during(2))
  const row = (i: number) => [...screen.place.querySelectorAll('li')].find(li => li.innerText.includes(names[i]))
  if (!row(0) || !row(3)) {
    expect(false, 'every song that played or comes next is an item of a list', read())
    return screen.close()
  }
  const label = (i: number) => {
    const part = row(i)!.parentElement!.closest('[aria-label], [aria-labelledby]')
    return part?.getAttribute('aria-label') ?? document.getElementById(part?.getAttribute('aria-labelledby') ?? '')?.textContent
  }
  expect(label(3) === 'Fila' && label(0) === 'Já tocaram', 'a screen reader calls the parts "Fila" and "Já tocaram"', [label(3), label(0)])

  /** How far the name of a song is from the page behind it, as WCAG counts it. */
  function contrast(i: number) {
    const name = [...row(i)!.querySelectorAll('*')].find(element => element.textContent === names[i])!
    let seen = 1
    for (let element: Element | null = name; element; element = element.parentElement) seen *= Number(getComputedStyle(element).opacity)
    const page = rgb(getComputedStyle(screen.place.querySelector('.room')!).backgroundColor)
    const light = (color: number[]) => color.map(c => c / 255).map(c => c <= 0.04045 ? c / 12.92 : ((c + 0.055) / 1.055) ** 2.4)
      .reduce((sum, c, i) => sum + c * [0.2126, 0.7152, 0.0722][i], 0.05)
    return light(rgb(getComputedStyle(name).color).map((c, i) => c * seen + page[i] * (1 - seen))) / light(page)
  }
  expect(contrast(0) < contrast(3) * 0.75 && contrast(0) >= 4.5,
    'a song that played is weaker than one that comes next, and still easy to read (4.5 or more)', [contrast(0), contrast(3)])

  // Taking and dropping.
  const middle = (i: number): Point => {
    const { left, width, top, height } = row(i)!.getBoundingClientRect()
    return { x: left + width / 2, y: top + height / 2 }
  }
  const soon = async (ok: () => boolean) => { for (let i = 0; i < 50 && !ok(); ++i) await pass(10) }
  /** Answers how the mouse looks over the last place. With `wanted`, gives the page time to draw it. */
  async function drag(from: Point, to: Point, wanted?: string) {
    pointer('pointerdown', from)
    for (let part = 1; part <= 4; ++part)
      pointer('pointermove', { x: from.x + (to.x - from.x) * part / 4, y: from.y + (to.y - from.y) * part / 4 })
    const cursor = () => getComputedStyle(document.elementFromPoint(to.x, to.y)!).cursor
    await (wanted ? soon(() => cursor() === wanted) : pass(20))
    const seen = cursor()
    pointer('pointerup', to)
    await pass(50)
    // The row of a song is an empty space until it lands.
    await soon(() => [0, 2, 3].every(row))
    return seen
  }
  screen.show(during(1))
  // One more, so there are three parts to try: a place in the queue, its end and what already played.
  screen.show({ queue: [...screen.state.queue, queued({ id: 'more', name: 'Garoa' })] })
  screen.asked()
  const cursor = await drag(middle(2), middle(0), 'not-allowed')
  expect(cursor === 'not-allowed', 'the mouse says that a song cannot be left among the ones that played', cursor)
  expect(!screen.asked().length, 'a song left among the ones that played goes back', 'a request')
  reads([2, 3], [0], 'after leaving a song among the ones that played')
  const { x, y } = middle(3), step = y - middle(2).y
  await drag(middle(2), { x, y: y + step })
  const asked = JSON.stringify(screen.asked())
  expect(asked === JSON.stringify([{ type: 'moveSong', songId: songs[2].id, afterId: 'more' }]),
    'a song still goes to the end of the queue, right above the line', asked)

  // A long queue scrolls by itself while a song waits near the lower edge, and stops where the queue ends.
  const many = Array.from({ length: 30 }, (_, i) => queued({ id: 'many-' + i, name: 'Garoa ' + i }))
  screen.show({ queue: [queued(songs[2]), ...many] })
  let scroller = row(2)!.parentElement!
  while (!/auto|scroll/.test(getComputedStyle(scroller).overflowY)) scroller = scroller.parentElement!
  const edge = { x: middle(2).x, y: scroller.getBoundingClientRect().bottom - 12 }
  const toLine = () => row(0)!.closest('section')!.getBoundingClientRect().top - edge.y
  pointer('pointerdown', middle(2))
  pointer('pointermove', edge)
  // Most of the way at once, to be quick.
  scroller.scrollTop += toLine() - 100
  for (let last = -1; last !== scroller.scrollTop;) {
    last = scroller.scrollTop
    await pass(100)
  }
  expect(toLine() >= 10 && toLine() <= 40, 'the list stops with the end of the queue right below the mouse, 10 to 40 px away', toLine())
  pointer('pointerup', edge)
  await pass(50)
  const end = JSON.stringify(screen.asked())
  expect(end === JSON.stringify([{ type: 'moveSong', songId: songs[2].id, afterId: 'many-29' }]),
    'letting go there leaves the song at the end of the queue', end)

  // The song that just played comes in with a short animation, which moves nothing else on the page.
  motion(true)
  screen.show(during(0, true))
  await pass(200)
  screen.show(during(1))
  const arriving = () => document.getAnimations().filter(({ effect }) => row(0)!.contains((effect as KeyframeEffect).target))
    .map(({ effect }) => ({
      ms: Number(effect!.getComputedTiming().endTime),
      changes: [...new Set((effect as KeyframeEffect).getKeyframes()
        .flatMap(({ offset, computedOffset, easing, composite, ...changed }) => Object.keys(changed)))],
    }))
  const slides = arriving()
  expect(slides.length > 0 && slides.every(({ ms, changes }) => ms <= 350 && changes.every(c => c === 'transform' || c === 'opacity')),
    'the song arrives with an animation of at most 350 ms, only by transform and opacity', slides)
  motion(false)
  screen.show(during(0, true))
  screen.show(during(1))
  expect(!document.getAnimations().length, 'with less motion, the song arrives at once', arriving())
  screen.close()

  // Each row reads the name of its song when it is drawn. The first of the queue is not counted: the player shows it too.
  // The name is hidden from React's development build, which reads the props of what it logs.
  let drawn = 0
  const hidden = <T extends Song>(song: T): T => Object.defineProperty({ ...song }, 'name',
    { value: song.name, enumerable: false, configurable: true, writable: true })
  const watched = <T extends Song>(song: T, id: string): T => Object.defineProperty({ ...song, id }, 'name',
    { enumerable: false, configurable: true, get() { ++drawn; return song.name } })
  const hundred = Array.from({ length: 100 }, (_, i) => i)
  const queue = hundred.map(i => i ? watched(queued(songs[i % 4]), 'next-' + i) : queued({ ...songs[1], id: 'next-0' }))
  const played = hundred.map(i => watched(songs[i % 4], 'played-' + i))
  const long = open({ ...during(0), queue, played })
  expect(drawn >= 199, 'the test counts the rows that are drawn, 99 and 100', drawn)
  drawn = 0
  long.show({ playback: { ...long.state.playback!, position: 61 } })
  expect(!drawn, 'one more second of music draws no row again', drawn)
  long.show({ queue: queue.map((song, i) => i === 50 ? hidden({ ...queued(songs[0]), id: song.id, ready: false, reading: { progress: 0.5 } }) : song) })
  expect(!drawn, 'the reading of one song draws no other row', drawn)
  long.show({ played: [...played, songs[0]] })
  expect(!drawn, 'one more song that played draws no other row again', drawn)
  long.close()
  style.removeProperty('--motion-fast')
  style.removeProperty('--motion-settle')
}
