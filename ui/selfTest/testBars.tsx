import { createRoot } from 'react-dom/client'
import type { Transport } from '../commands'
import type { Request, RoomStatus } from '../contract.generated'
import { LiveRoom } from '../room/LiveRoom'
import { scenes } from '../room/scenes'
import type { Playback, RoomState, TransitionType } from '../room/state'
import { apart, frames, motion, open, pass, rgb, songColor, soon, withText, type Expect } from './openRoom'
import { pointer } from './testScreen'

type Screen = ReturnType<typeof open>

// The engine measures 48 bars, from 30 Hz to 16 kHz, and 60 dB above silence is a loud song.
const loud = 60
const sound = (from: number, to: number, level = loud) => Float32Array.from({ length: 48 }, (_, i) => i >= from && i < to ? level : 0)
const everything = sound(0, 48), silence = sound(0, 0)

/** What is drawn behind the words now. Every measure goes from 0 to 1, along the width or the height of the panel. */
function picture({ player }: Screen) {
  const canvas = player.querySelector('canvas'), { width = 1, height = 1 } = canvas ?? {}
  const data = canvas?.getContext('2d')?.getImageData(0, 0, width, height).data ?? new Uint8ClampedArray(4)
  const alpha = (x: number, y: number) => data[(y * width + x) * 4 + 3]
  const most = (from: number, to: number, count: (x: number) => number) =>
    Math.max(...Array.from({ length: Math.floor((to - from) * width) }, (_, i) => count(Math.ceil(from * width) + i))) / height
  function run(x: number, ceiling: boolean) {
    let length = 0
    while (length < height && alpha(x, ceiling ? length : height - 1 - length) > 8) ++length
    return length
  }
  function top(x: number) {
    let y = 0
    while (y < height && alpha(x, y) <= 8) ++y
    return height - y
  }
  /** The strongest color of a line of the drawing, without how strong it is. */
  function color(y: number) {
    let best = 0
    for (let x = 1; x < width; ++x) if (alpha(x, y) > alpha(best, y)) best = x
    return [...data.slice((y * width + best) * 4, (y * width + best) * 4 + 3)]
  }
  return {
    canvas, data,
    /** How high the bars go from the floor, and how low from the ceiling. */
    floor: (from = 0, to = 1) => most(from, to, x => run(x, false)),
    ceiling: (from = 0, to = 1) => most(from, to, x => run(x, true)),
    /** The highest thing drawn, which may be the mark of a bar that already fell. */
    highest: () => most(0, 1, top),
    /** How strong the color is along one bar near a part of the width, from the ceiling to the floor. From 0 to 255. */
    bar(from: number) {
      const columns = Array.from({ length: 26 }, (_, i) =>
        Array.from({ length: height }, (_, y) => alpha(Math.round(from * width) + i, y)))
      const paint = columns.map(column => column.reduce((sum, strength) => sum + strength, 0))
      return columns[paint.indexOf(Math.max(...paint))]
    },
    /** Where there is something, along a few lines from the ceiling to the floor. */
    shape: () => Array.from({ length: 20 * height },
      (_, i) => alpha(Math.floor((i % 20 + 0.5) / 20 * width), Math.floor(i / 20)) > 8 ? 1 : 0).join(''),
    floorColor: () => color(height - 1), ceilingColor: () => color(0),
    /** The brightest color behind a part of the page, together with the panel. */
    behind(part: DOMRect, panel: number[], brightness: (color: number[]) => number) {
      if (!canvas) return panel
      const { left, top, width: wide, height: high } = canvas.getBoundingClientRect()
      const [x1, x2] = [part.left - left, part.right - left].map(x => Math.min(width, Math.max(0, Math.round(x / wide * width))))
      const [y1, y2] = [part.top - top, part.bottom - top].map(y => Math.min(height, Math.max(0, Math.round(y / high * height))))
      let brightest = panel
      for (let y = y1; y < y2; ++y) for (let x = x1; x < x2; ++x) {
        const strength = alpha(x, y) / 255
        const color = panel.map((value, i) => data[(y * width + x) * 4 + i] * strength + value * (1 - strength))
        if (brightness(color) > brightness(brightest)) brightest = color
      }
      return brightest
    },
  }
}

/** Waits until the bars and the marks stop, as they do when the sound is always the same. */
async function settled(look: () => ReturnType<typeof picture>) {
  for (const end = performance.now() + 5000; performance.now() < end;) {
    const before = look().shape()
    // Some screens draw 180 frames a second, and a movement ends slowly.
    await Promise.all([frames(5), pass(60)])
    if (look().shape() === before) return
  }
}

/** Counts how many times the page asks to draw again while something happens. */
async function framesDuring(what: () => Promise<unknown>) {
  const real = window.requestAnimationFrame
  let count = 0
  window.requestAnimationFrame = then => { ++count; return real.call(window, then) }
  try { await what() } finally { window.requestAnimationFrame = real }
  return count
}

/** Takes the place of the clock of the screen, so every frame can be looked at, 60 a second, in a machine of any speed. */
function film() {
  const { requestAnimationFrame, cancelAnimationFrame } = window
  let waiting = new Map<number, FrameRequestCallback>(), id = 0, time = performance.now()
  window.requestAnimationFrame = then => { waiting.set(++id, then); return id }
  window.cancelAnimationFrame = id => { waiting.delete(id) }
  return {
    frame() {
      const now = waiting
      waiting = new Map()
      time += 1000 / 60
      for (const then of now.values()) then(time)
    },
    end: () => Object.assign(window, { requestAnimationFrame, cancelAnimationFrame }),
  }
}

/** A screen where the test chooses what each song sounds like now. Without anything, the levels are still on their way. */
function listen(first: RoomState) {
  const now: Record<string, Float32Array | undefined> = {}
  let asked = 0
  const screen = open(first, songId => { ++asked; return now[songId] })
  return { screen, now, asked: () => asked, look: () => picture(screen) }
}

/** The bars of one song, which show what is heard. */
export async function testBars(expect: Expect) {
  motion(true)
  const { screen, now, asked, look } = listen(scenes.playing.state)
  const playback = scenes.playing.state.playback!
  const { canvas } = look()
  if (!canvas) {
    expect(false, 'the player has bars, in a canvas', 'none')
    return screen.close()
  }
  const [panel, bars] = [screen.player, canvas].map(element => element.getBoundingClientRect())
  expect([bars.left - panel.left, bars.right - panel.right, bars.top - panel.top, bars.bottom - panel.bottom]
    .every(gap => Math.abs(gap) <= 1), 'the bars fill the whole panel', [panel, bars])
  expect(!!canvas.closest('[aria-hidden="true"]'), 'a screen reader says nothing about the bars', canvas.outerHTML)

  now.mare = sound(0, 12)
  await soon(() => look().floor(0, 0.2) > 0.5)
  let is = look()
  expect(is.floor(0, 0.2) > 0.5 && is.floor(0.3) < 0.05, 'low sounds move the bars on the left only', [is.floor(0, 0.2), is.floor(0.3)])
  expect(apart(is.floorColor(), songColor(screen.player)) <= 12, 'the bars have the color of the song', is.floorColor())

  // A jump, or just the music going on.
  const changes = new MutationObserver(() => {})
  changes.observe(screen.place, { attributes: true, characterData: true, childList: true, subtree: true })
  now.mare = sound(36, 48)
  await soon(() => look().floor(0.8) > 0.5 && look().floor(0, 0.7) < 0.05)
  is = look()
  expect(is.floor(0.8) > 0.5 && is.floor(0, 0.7) < 0.05, 'high sounds move the bars on the right only', [is.floor(0, 0.7), is.floor(0.8)])
  expect(!changes.takeRecords().length, 'only the drawing changes, and nothing else in the page', 'other changes')
  changes.disconnect()

  now.mare = everything
  await soon(() => look().floor() > 0.5)
  now.mare = undefined
  await soon(() => look().floor() < 0.3)
  is = look()
  expect(is.highest() > is.floor() + 0.1, 'a mark stays where each bar was, and falls after it', [is.floor(), is.highest()])
  await soon(() => look().highest() < 0.05)
  expect(look().highest() < 0.05, 'the bars and the marks fall while the levels are on their way', look().highest())

  /** Nothing is worth drawing, so soon nothing is done. */
  async function stopped(when: string) {
    let drawings = 1, readings = 1
    for (const end = performance.now() + 3000; (drawings || readings) && performance.now() < end;) {
      const before = asked()
      drawings = await framesDuring(() => pass(100))
      readings = asked() - before
    }
    expect(!drawings && !readings, `${when}, nothing is drawn and no level is read`, `${drawings} frames and ${readings} readings in 0.1 s`)
  }
  now.mare = sound(0, 48, 40)
  await soon(() => look().floor() > 0.2)
  is = look()
  screen.show({ playback: { ...playback, state: 'paused' } })
  await soon(() => look().highest() < 0.05)
  expect(is.floor() > 0.2 && look().highest() < 0.05, 'the bars fall in a pause', [is.floor(), look().highest()])
  await stopped('in a pause, after the bars fell')
  now.mare = everything
  screen.show({ playback })
  await soon(() => look().floor() > 0.5)
  expect(look().floor() > 0.5, 'the bars come back after a pause', look().floor())

  const visible = (is: boolean) => {
    if (is) Reflect.deleteProperty(document, 'visibilityState')
    else Object.defineProperty(document, 'visibilityState', { value: 'hidden', configurable: true })
    document.dispatchEvent(new Event('visibilitychange'))
  }
  visible(false)
  await stopped('with the window hidden')
  visible(true)
  now.mare = sound(0, 12)
  await soon(() => look().floor(0.3) < 0.05)
  expect(look().floor(0.3) < 0.05, 'the bars go on when the window is seen again', look().floor(0.3))
  screen.close()
  await stopped('with the screen closed')
  motion()
}

/** One song at the ceiling and the other on the floor. */
export async function testChange(expect: Expect) {
  motion(true)
  const { state } = scenes.mixing, { mix, song } = state.playback
  const alone: Playback = { state: 'playing', song, position: 100 }
  const { screen, now, asked, look } = listen({ ...state, playback: alone })
  if (!look().canvas) {
    expect(false, 'the player has bars, in a canvas', 'none')
    return screen.close()
  }
  now.mare = now.lume = everything
  const [mare, lume] = [songColor(screen.player), (screen.show({ playback: { ...alone, song: mix.to } }), songColor(screen.player))]
  function each(type: TransitionType, part: number): Playback {
    return { ...state.playback, mix: { ...mix, transition: { type, seconds: 8 }, elapsed: 8 * part, total: 8 } }
  }
  function both(when: string) {
    const is = look(), names = [song, mix.to].map(({ name }) => withText(screen.player, name))
    expect(is.ceiling() > 0.15 && is.floor() > 0.15 && is.ceiling() + is.floor() < 1,
      `${when}, one song comes from the ceiling and the other from the floor, without touching`, [is.ceiling(), is.floor()])
    expect(apart(is.ceilingColor(), mare) <= 12 && apart(is.floorColor(), lume) <= 12,
      `${when}, the one that leaves is at the ceiling, each with its color`, [is.ceilingColor(), mare, is.floorColor(), lume])
    expect(names.every((name, i) => name && apart(rgb(getComputedStyle(name).color), [mare, lume][i]) <= 2),
      `${when}, each name has the color of its bars`, names.map(name => name && getComputedStyle(name).color))
  }

  screen.show({ playback: alone })
  await soon(() => look().floor() > 0.5)
  const strength = []
  for (const part of [0.15, 0.85]) {
    screen.show({ playback: each('crossfade', part) })
    // The way to the ceiling starts too slowly to be seen as a movement.
    await soon(() => look().ceiling() > 0.02)
    await settled(look)
    strength.push([look().ceiling(), look().floor()])
  }
  const [early, late] = strength
  expect(early[0] > late[0] + 0.1 && late[1] > early[1] + 0.1, 'one song gives its place to the other little by little', strength)
  for (const type of ['crossfade', 'bassSwap', 'fade'] as const) {
    screen.show({ playback: each(type, 0.5) })
    await settled(look)
    both(`in the middle of a ${type}`)
  }
  screen.show({ playback: { ...alone, song: mix.to } })
  await soon(() => look().floor() > 0.5 && look().ceiling() < 0.02)
  const is = look()
  expect(is.floor() > 0.5 && is.ceiling() < 0.02 && apart(is.floorColor(), lume) <= 12,
    'after the change, the new song has the whole panel, with its color', [is.ceiling(), is.floor(), is.floorColor()])

  // Without a passage, the color and the name change at once.
  screen.show({ playback: alone })
  await soon(() => apart(look().floorColor(), mare) <= 12)
  const before = look().floorColor()
  screen.show({ playback: { ...alone, song: mix.to } })
  await frames(2)
  expect(apart(before, mare) <= 12 && apart(look().floorColor(), lume) <= 12 && look().ceiling() < 0.02,
    'a cut paints the bars with the color of the new song', [before, mare, look().floorColor(), lume])
  screen.close()

  // With less motion the bars stand still, and the change is still seen by the places and by the colors.
  motion(false)
  const calm = listen({ ...state, playback: alone })
  calm.now.mare = calm.now.lume = everything
  await soon(() => calm.look().floor() > 0.15)
  async function still(when: string) {
    await pass(30)
    const { data } = calm.look(), before = calm.asked()
    calm.now.mare = calm.now.mare === everything ? silence : everything
    const drawings = await framesDuring(() => pass(100)), now = calm.look().data
    expect(!drawings && calm.asked() === before && now.every((value, i) => value === data[i]),
      `with less motion, ${when}, the bars stand still`, `${drawings} frames, ${calm.asked() - before} readings`)
  }
  await still('with one song')
  const first = calm.look()
  expect(first.floor() > 0.15 && apart(first.floorColor(), mare) <= 12, 'with less motion, the bars have the color of the song',
    [first.floor(), first.floorColor(), mare])
  calm.screen.show({ playback: each('crossfade', 0.5) })
  await still('during a change')
  const change = calm.look()
  expect(change.ceiling() > 0.15 && change.floor() > 0.15 && apart(change.ceilingColor(), mare) <= 12
    && apart(change.floorColor(), lume) <= 12, 'with less motion, a change shows both songs, each in its place and with its color',
  [change.ceiling(), change.ceilingColor(), change.floor(), change.floorColor()])
  calm.screen.show({ playback: each('crossfade', 0.9) })
  await still('later in the change')
  expect(calm.look().shape() === change.shape(), 'with less motion, the bars do not grow during the change', 'another drawing')
  calm.screen.close()
  motion()
}

/** Every frame of a whole change. One song takes the place of the other, and no bar ever jumps. */
export async function testPassage(expect: Expect) {
  motion(true)
  const clock = film(), wait = (seconds: number) => { for (let i = 0; i < seconds * 60; ++i) clock.frame() }
  try {
    const { state } = scenes.mixing, { mix, song } = state.playback, total = 4
    const alone: Playback = { state: 'playing', song, position: 100 }, after: Playback = { state: 'playing', song: mix.to, position: total }
    const { screen, now, look } = listen({ ...state, playback: alone })
    if (!look().canvas) return expect(false, 'the player has bars, in a canvas', 'none')
    const during = (elapsed: number) =>
      screen.show({ playback: { ...state.playback, mix: { ...mix, transition: { type: 'crossfade', seconds: total }, elapsed, total } } })
    /** Where a bar starts and ends, from the ceiling. */
    function ends(bar: number[]) {
      const painted = bar.flatMap((strength, y) => strength > 8 ? [y] : [])
      return [painted[0] ?? 0, painted[painted.length - 1] ?? 0]
    }
    function bars() {
      const is = look()
      return [0.02, 0.3, 0.7, 0.96].map(place => is.bar(place))
    }
    const height = () => { const [[bar]] = [bars()], [top, bottom] = ends(bar); return (bottom - top) / bar.length }
    /** Follows a few bars while something happens, and keeps the most that changed from one frame to the next. */
    function follow(seconds: number, happens: (second: number) => void) {
      const most = { moved: 0, faded: 0 }
      let least = 1, before = bars()
      for (let i = 0; i < seconds * 60; ++i) {
        // The engine tells the position 10 times a second.
        if (i % 6 === 0) happens(i / 60)
        clock.frame()
        const after = bars()
        for (const [k, bar] of after.entries()) {
          const [[top, bottom], [lastTop, lastBottom]] = [bar, before[k]].map(ends)
          // A bar that was not there starts, or ends, from the size of nothing.
          const moved = !lastBottom || !bottom ? [bottom - top, lastBottom - lastTop] : [top - lastTop, bottom - lastBottom]
          most.moved = Math.max(most.moved, ...moved.map(way => Math.abs(way) / bar.length))
          least = Math.min(least, (bottom - top) / bar.length)
          // The mark is right above the bar, and the ends are only half painted.
          for (let y = Math.max(top, lastTop) + 8; y < Math.min(bottom, lastBottom) - 1; ++y)
            most.faded = Math.max(most.faded, Math.abs(bar[y] - before[k][y]))
        }
        before = after
      }
      return { ...most, least }
    }
    const steady = ({ moved, faded }: ReturnType<typeof follow>, way: number) => moved <= way && faded <= 12

    // The same sound in both, but one at a time, or their bars would be together. At the top they would fill the whole
    // way, and nobody would see them jump.
    const medium = sound(0, 48, 46), heights: number[][] = []
    for (const [who, heard] of [['leaves', song], ['comes in', mix.to]] as const) {
      screen.show({ playback: alone })
      now.mare = now.lume = silence
      now[heard.id] = medium
      wait(2.5)
      const [first] = bars().map(ends)
      const start = follow(0.5, during), [halfway] = bars().map(ends), end = follow(0.5, more => during(0.5 + more))
      const tall = [height()], [last] = bars().map(ends)
      expect(steady(start, 0.05) && steady(end, 0.05), `at the start of a change, no bar of the song that ${who} jumps or fades from one frame to the next`, [start, end])
      if (who === 'leaves') {
        expect(first[1] > first[0] && last[0] <= 1 && last[1] < first[1] * 0.7, 'the song that leaves goes from the floor to the ceiling', [first, last])
        expect(halfway[0] < first[0] && halfway[0] > last[0] + 5 && halfway[1] < first[1] - 5, 'after half a second it is still on its way',
          [first, halfway, last])
        expect(Math.min(start.least, end.least) > 0.2, 'at the start of a change the bars are always there', [start, end])
      }
      const rest = []
      for (let second = 1; second < total; ++second) {
        rest.push(follow(1, more => during(second + more)))
        tall.push(height())
      }
      rest.push(follow(1, () => screen.show({ playback: after })))
      tall.push(height())
      expect(rest.every(part => steady(part, 0.017)), `until the end, the bars of the song that ${who} never go in steps`, rest)
      heights.push(tall)
    }
    const [leaves, comes] = heights, [, half] = comes
    expect(comes.every((is, i) => !i || i === total || is > comes[i - 1] + 0.1), 'the song that comes in grows during the whole change', comes)
    expect(leaves.every((is, i) => !i || i === total || is < leaves[i - 1] - 0.1), 'the song that leaves gets smaller during the whole change', leaves)
    expect(Math.abs(leaves[1] - half) < 0.1, 'in the middle of a change, the two songs have the same size', [leaves[1], half])
    expect(comes[total - 1] > comes[total] * 0.9 && comes[total] > 0.6, 'at the end of a change, the new song already has almost the whole panel',
      comes)

    screen.show({ playback: alone })
    now.mare = now.lume = everything
    wait(2.5)
    const one = Math.max(...bars().flat())
    let strongest = 0
    for (let i = 0; i < 60; ++i) {
      if (i % 6 === 0) during(i / 60)
      clock.frame()
      strongest = Math.max(strongest, ...bars().flat())
    }
    expect(strongest <= one + 3, 'the song that comes in is never drawn over the one that leaves', [one, strongest])
    for (const part of [0.1, 0.3, 0.5, 0.7, 0.9]) {
      during(part * total)
      wait(1.5)
      const is = [look().ceiling(), look().floor()]
      expect(is[0] > 0.05 && is[1] > 0.05 && is[0] + is[1] < 1, `with ${part * 100}% of a change, two loud songs do not touch`, is)
    }
    now.mare = medium
    during(total * 0.75)
    wait(1.5)
    screen.show({ playback: after })
    const ceiling = look().ceiling()
    clock.frame()
    expect(ceiling > 0.01 && look().ceiling() > ceiling / 2, 'the song that left falls away, and is not taken from the screen',
      [ceiling, look().ceiling()])
    // Someone goes back to it while its bars still fall.
    screen.show({ playback: { state: 'playing', song, position: 0 } })
    clock.frame()
    expect(apart(look().floorColor(), songColor(screen.player)) <= 12 && look().ceiling() > 0.01,
      'going back to the song that just left does not mix the two colors', [look().floorColor(), songColor(screen.player), look().ceiling()])
    screen.close()
  } finally {
    clock.end()
    motion()
  }
}

/** How bright a color is, by the rule of the contrast (WCAG 2). */
function brightness(color: number[]) {
  const [r, g, b] = color.map(value => value / 255).map(v => v <= 0.04045 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4)
  return 0.2126 * r + 0.7152 * g + 0.0722 * b
}

/** Reads every text of the player over the bars, with all of them at the top and while they fall, in several colors. */
export async function testReading(expect: Expect) {
  motion(true)
  const { random } = Math
  const panelColor = (player: Element) => rgb(getComputedStyle(player).backgroundColor)
  function worst(screen: Screen) {
    const is = picture(screen), panel = panelColor(screen.player), texts = []
    const words = document.createTreeWalker(screen.player, NodeFilter.SHOW_TEXT)
    while (words.nextNode()) {
      const element = words.currentNode.parentElement!, text = words.currentNode.textContent!.trim()
      // Words only for who hears the screen, and the ones on a color of their own.
      if (!text || element.offsetWidth <= 1 || element.closest('[aria-hidden="true"]')) continue
      let own: Element | null = element
      while (own !== screen.player && getComputedStyle(own!).backgroundColor === 'rgba(0, 0, 0, 0)') own = own!.parentElement
      if (own !== screen.player) continue
      const range = document.createRange()
      range.selectNodeContents(words.currentNode)
      const behind = brightness(is.behind(range.getBoundingClientRect(), panel, brightness))
      const front = brightness(rgb(getComputedStyle(element).color))
      texts.push({ text, contrast: (Math.max(front, behind) + 0.05) / (Math.min(front, behind) + 0.05) })
    }
    return texts.sort((a, b) => a.contrast - b.contrast)
  }
  let level = 76.5
  try {
    const colors = new Set<string>()
    const { playback: change } = scenes.mixing.state
    const mixing = (part: number) => ({ ...scenes.mixing.state, playback: { ...change, mix: { ...change.mix, elapsed: change.mix.total * part } } })
    const cases: Record<string, [state: RoomState, draws: number[], reached: number]> = {
      playing: [scenes.playing.state, [0, 0.3, 0.6, 0.95], 0.8], refused: [scenes.refused.state, [0.4], 0.8],
      starting: [mixing(0.05), [0.6], 0], mixing: [mixing(0.5), [0.2, 0.8], 0.4], ending: [mixing(0.95), [0.2, 0.8], 0.8],
    }
    for (const [name, [state, draws, high]] of Object.entries(cases))
      for (const draw of draws) {
        // The colors are drawn, so each time it is another one. The two songs of a change draw one after the other.
        Math.random = () => draw
        const { playback } = state, mix = playback!.mix
        const id = (song: string) => `${name}-${draw}-${song}`
        const screen = open({
          ...state, playback: { ...playback!, song: { ...playback!.song, id: id('one') }, mix: mix && { ...mix, to: { ...mix.to, id: id('two') } } },
        }, () => sound(0, 48, level))
        await settled(() => picture(screen))
        const reached = picture(screen).floor(), [least, ...others] = worst(screen)
        colors.add(String(songColor(screen.player)))
        const when = `in the scene "${name}", with the song in ${songColor(screen.player).join(', ')}`
        expect(reached > high, `${when}, the bars are at the top`, reached)
        expect(others.length >= 3 && least.contrast >= 4.5, `${when}, every text has a contrast of at least 4.5`, least)
        if (name === 'playing' && !draw) {
          level = 0
          const falling = [least]
          for (const end = performance.now() + 5000; picture(screen).highest() > 0.05 && performance.now() < end; await frames(1))
            falling.push(worst(screen)[0])
          const [darkest] = falling.sort((a, b) => a.contrast - b.contrast)
          expect(darkest.contrast >= 4.5, `${when}, the same is true while the bars and their marks fall`, darkest)
          level = 76.5
        }
        screen.close()
      }
    expect(colors.size >= 4, 'the texts are read over at least 4 colors', [...colors])
  } finally {
    Math.random = random
    motion()
  }
}

/** LiveRoom in a real page: bars come from readSpectrum and move when jumping on the progress bar (#206). */
export async function testLiveBars(expect: Expect) {
  motion(true)
  const rate = 48000, stepsPerSecond = 30, unitDb = 0.5, bars = 48
  const edgesHz = Array.from({ length: bars + 1 }, (_, i) => 30 * (16000 / 30) ** (i / bars))
  const ok = { ok: true, revision: 0, canUndo: false, canRedo: false } as const
  const song = { id: 'live-1', name: 'Maré', artist: 'Nina Sul', seconds: 120, bpm: 120 }
  const room: RoomStatus = {
    revision: 1, blocked: {}, notices: [], queue: [],
    playback: {
      state: 'playing', song, startSample: 0, endSample: 120 * rate, changeSample: 120 * rate,
      sound: { mediaId: 'live-m1', startSample: 0, sourceOffsetSamples: 0, speed: 1, volume: [[0, 0]] },
    },
  }
  let sample = 10 * rate
  let spectrumCalls = 0
  const transport: Transport = {
    async send(text) {
      const request: Request = JSON.parse(text)
      if (request.op === 'readChat')
        return JSON.stringify({ ...ok, chat: { revision: 1, agents: [], askFirst: false, turns: [] } })
      if (request.op === 'readRoom') return JSON.stringify({ ...ok, room })
      if (request.op === 'readTransport')
        return JSON.stringify({ ...ok, transport: { state: 'playing', sample, sampleRate: rate, output: 'ready' } })
      if (request.op === 'seek') {
        sample = request.sample
        return JSON.stringify({ ...ok, transport: { state: 'playing', sample, sampleRate: rate, output: 'ready' } })
      }
      if (request.op === 'readSpectrum') {
        ++spectrumCalls
        const { startSample, endSample } = request.range
        const firstStep = Math.ceil(startSample / rate * stepsPerSecond)
        const bytes: number[] = []
        // First half (0..60 s): low sounds only; second half (60..120 s): high sounds only.
        for (let step = firstStep; step < 120 * stepsPerSecond && step / stepsPerSecond * rate < endSample; ++step) {
          const sec = step / stepsPerSecond
          for (let bar = 0; bar < bars; ++bar) bytes.push((sec < 60 ? bar < 12 : bar >= 36) ? Math.round(60 / unitDb) : 0)
        }
        return JSON.stringify({
          ...ok,
          spectrum: {
            mediaId: request.mediaId, state: 'ready', stepsPerSecond, firstStep, edgesHz, unitDb,
            levels: btoa(bytes.map(b => String.fromCharCode(b)).join('')),
          },
        })
      }
      return JSON.stringify(ok)
    },
    listen: () => () => {},
  }

  const place = document.body.appendChild(document.createElement('div'))
  Object.assign(place.style, { position: 'fixed', inset: '0' })
  const root = createRoot(place)
  try {
    root.render(<LiveRoom transport={transport} />)
    const player = () => place.querySelector<HTMLElement>('[aria-label="Reprodução"]')
    await soon(() => !!player()?.querySelector('canvas'))
    const panel = player()
    const look = () => picture({ player: panel! } as Screen)
    if (!panel || !look().canvas) {
      expect(false, 'LiveRoom renders the bars canvas in the player', panel ? 'no canvas' : 'no player')
      return
    }
    await soon(() => look().floor(0, 0.25) > 0.4)
    expect(spectrumCalls > 0, 'LiveRoom reads levels from readSpectrum', spectrumCalls)
    expect(look().floor(0, 0.25) > 0.4 && look().floor(0.75, 1) < 0.05,
      'before jumping, low sounds light up the bars on the left only', [look().floor(0, 0.25), look().floor(0.75, 1)])

    const bar = panel.querySelector<HTMLElement>('[role="slider"]')!
    const { left, width, top, height } = bar.getBoundingClientRect()
    const target = { x: left + width * 0.75, y: top + height / 2 }
    pointer('pointerdown', target)
    pointer('pointerup', target)

    await soon(() => look().floor(0.75, 1) > 0.4 && look().floor(0, 0.25) < 0.05)
    expect(look().floor(0.75, 1) > 0.4 && look().floor(0, 0.25) < 0.05,
      'after jumping to the second half, high sounds light up the bars on the right only',
      [look().floor(0, 0.25), look().floor(0.75, 1)])
  } finally {
    root.unmount()
    place.remove()
    motion()
  }
}
