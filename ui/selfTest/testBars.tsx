import { scenes } from '../room/scenes'
import type { Playback, RoomState, TransitionType } from '../room/state'
import { apart, motion, open, pass, rgb, songColor, soon, withText, type Expect } from './openRoom'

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

/** Counts how many times the page asks to draw again while something happens. */
async function framesDuring(what: () => Promise<unknown>) {
  const real = window.requestAnimationFrame
  let frames = 0
  window.requestAnimationFrame = then => { ++frames; return real.call(window, then) }
  try { await what() } finally { window.requestAnimationFrame = real }
  return frames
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
  await soon(() => look().floor(0.8) > 0.5 && look().floor(0, 0.7) < 0.05, 2000)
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
  await soon(() => look().highest() < 0.05, 4000)
  expect(look().highest() < 0.05, 'the bars and the marks fall while the levels are on their way', look().highest())

  /** Nothing is worth drawing, so soon nothing is done. */
  async function stopped(when: string) {
    let frames = 1, readings = 1
    for (const end = performance.now() + 1500; (frames || readings) && performance.now() < end;) {
      const before = asked()
      frames = await framesDuring(() => pass(100))
      readings = asked() - before
    }
    expect(!frames && !readings, `${when}, nothing is drawn and no level is read`, `${frames} frames and ${readings} readings in 0.1 s`)
  }
  now.mare = sound(0, 48, 40)
  await soon(() => look().floor() > 0.2)
  is = look()
  screen.show({ playback: { ...playback, state: 'paused' } })
  await soon(() => look().highest() < 0.05, 4000)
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
  await soon(() => look().floor(0.3) < 0.05, 2000)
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
    // Long enough for the bars to settle. In the first step, the song also goes up to the ceiling.
    await pass(part < 0.5 ? 700 : 350)
    strength.push([look().ceiling(), look().floor()])
  }
  const [early, late] = strength
  expect(early[0] > late[0] + 0.1 && late[1] > early[1] + 0.1, 'one song gives its place to the other little by little', strength)
  for (const type of ['crossfade', 'bassSwap', 'fade'] as const) {
    screen.show({ playback: each(type, 0.5) })
    await soon(() => look().ceiling() > 0.15)
    both(`in the middle of a ${type}`)
  }
  screen.show({ playback: { ...alone, song: mix.to } })
  await soon(() => look().floor() > 0.5 && look().ceiling() < 0.02, 2000)
  const is = look()
  expect(is.floor() > 0.5 && is.ceiling() < 0.02 && apart(is.floorColor(), lume) <= 12,
    'after the change, the new song has the whole panel, with its color', [is.ceiling(), is.floor(), is.floorColor()])

  // Without a passage, the color and the name change at once.
  screen.show({ playback: alone })
  await soon(() => apart(look().floorColor(), mare) <= 12)
  screen.show({ playback: { ...alone, song: mix.to } })
  await soon(() => apart(look().floorColor(), lume) <= 12, 200)
  expect(apart(look().floorColor(), lume) <= 12 && look().ceiling() < 0.02, 'a cut paints the bars with the color of the new song',
    [look().floorColor(), lume])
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
    const frames = await framesDuring(() => pass(100)), now = calm.look().data
    expect(!frames && calm.asked() === before && now.every((value, i) => value === data[i]),
      `with less motion, ${when}, the bars stand still`, `${frames} frames, ${calm.asked() - before} readings`)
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
  calm.screen.close()
  motion()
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
    const cases = { playing: [0, 0.3, 0.6, 0.95], mixing: [0.2, 0.8], refused: [0.4] }
    for (const [name, draws] of Object.entries(cases))
      for (const draw of draws) {
        // The colors are drawn, so each time it is another one. The two songs of a change draw one after the other.
        Math.random = () => draw
        const state: RoomState = scenes[name as keyof typeof cases].state, { playback } = state, mix = playback!.mix
        const id = (song: string) => `${name}-${draw}-${song}`
        const screen = open({
          ...state, playback: { ...playback!, song: { ...playback!.song, id: id('one') }, mix: mix && { ...mix, to: { ...mix.to, id: id('two') } } },
        }, () => sound(0, 48, level))
        await pass(mix ? 700 : 150)
        const reached = picture(screen).floor(), [least, ...others] = worst(screen)
        colors.add(String(songColor(screen.player)))
        const when = `in the scene "${name}", with the song in ${songColor(screen.player).join(', ')}`
        expect(reached > (mix ? 0.15 : 0.8), `${when}, the bars are at the top`, reached)
        expect(others.length >= 4 && least.contrast >= 4.5, `${when}, every text has a contrast of at least 4.5`, least)
        if (name === 'playing' && !draw) {
          level = 0
          const falling = [least]
          for (const end = performance.now() + 800; performance.now() < end; await pass(20)) falling.push(worst(screen)[0])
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
