import { scenes } from '../room/scenes'
import type { Playback, QueuedSong, RoomState } from '../room/state'
import { apart, button, open, pass, rgb, songColor, soon, withText, type Expect } from './openRoom'

/** Where each thing of the player is. */
export async function testPanel(expect: Expect) {
  const { state } = scenes.playing
  const { playback, queue } = state, long = Array(9).fill('Brisa Lume Pulso Maré').join(' ')
  const screen = open(state)
  const where = ({ left, right, top, bottom }: DOMRect) =>
    `${Math.round(left)} to ${Math.round(right)} across, ${Math.round(top)} to ${Math.round(bottom)} down`
  const box = (element?: Element | null) => element?.getBoundingClientRect() ?? new DOMRect(NaN, NaN)
  const middle = ({ left, width }: DOMRect) => left + width / 2, level = ({ top, height }: DOMRect) => top + height / 2
  const cases: [string, Partial<RoomState>][] = [
    ['with short names', {}],
    ['with a long name playing', { playback: { ...playback!, song: { ...playback!.song, name: long } } }],
    ['with a long name next', { queue: [{ ...queue[0], name: long }] }],
  ]
  for (const [when, change] of cases) {
    screen.show({ playback, queue, ...change })
    const { player } = screen, play = button(player, 'Pausar'), next = button(player, 'Próxima')
    const back = box(button(player, 'Voltar ao começo'))
    const panel = box(player), round = box(play), side = box(next), line = box(player.querySelector('[role="slider"]'))
    expect(Math.abs(middle(round) - middle(panel)) <= 1, `${when}, Pausar is in the middle of the panel`,
      `${middle(round) - middle(panel)} px away`)
    expect(side.left > round.right && side.left - round.right < round.width && Math.abs(level(side) - level(round)) <= 2,
      `${when}, Próxima is right beside Pausar`, [round, side].map(where))
    expect(Math.abs((round.left - back.right) - (side.left - round.right)) <= 1 && Math.abs(level(back) - level(round)) <= 2,
      `${when}, Voltar ao começo is on the other side, just as close`, [back, round, side].map(where))
    const [now, end] = ['02:24', '04:00'].map(time => box(withText(player, time)))
    expect(line.top >= round.bottom && now.right <= line.left && end.left >= line.right
      && [now, end].every(time => Math.abs(level(time) - level(line)) <= 3),
    `${when}, the progress line is below, between the time and the length`, [round, now, line, end].map(where))
  }
  screen.show({ playback, queue })
  const play = button(screen.player, 'Pausar'), { left, top, width, height } = box(play)
  // The corners of a round button are not a part of it.
  expect(Math.abs(width - height) <= 1 && document.elementFromPoint(left + 2, top + 2)?.closest('button') !== play,
    'Pausar is round', `${width} x ${height}`)
  expect(!button(screen.player, 'Repetir'), 'there is no Repetir button before it works', 'one')

  // What comes next leaves during a change, and the bars behind the words must not jump then (#554).
  const tall = ([['one song', { playback, queue }], ['a change', scenes.mixing.state], ['a mashup next', scenes.bridgeNext.state],
    ['a mashup', scenes.bridgePlaying.state]] as const).map(([when, state]) => {
    screen.show(state)
    return { when, height: Math.round(box(screen.player).height) }
  })
  expect(tall.every(({ height }) => height === tall[0].height), 'the panel keeps its height, whatever plays', tall)
  screen.show({ playback, queue })

  // Going back, also while the songs change. The engine chooses the song.
  for (const [when, state] of [['while a song plays', { playback }], ['during a change', scenes.mixing.state]] as const) {
    screen.show(state)
    screen.asked()
    button(screen.player, 'Voltar ao começo')!.click()
    await pass(0)
    const asked = screen.asked()
    expect(asked.length === 1 && asked[0].type === 'previous', `${when}, Voltar ao começo asks to go back`, asked)
  }
  function written(state: Partial<RoomState>, wanted: string) {
    screen.show(state)
    const words = document.createTreeWalker(screen.player, NodeFilter.SHOW_TEXT), found = []
    while (words.nextNode()) if (words.currentNode.parentElement!.offsetWidth > 1) found.push(words.currentNode.textContent)
    const got = found.join(' ').replace(/\s+/g, ' ').trim()
    expect(got === wanted, `the player only writes "${wanted}"`, got)
  }
  written({ playback }, 'Maré Nina Sul · 120 BPM A seguir Brisa · Lia Vale Transição · suave · 8 s 02:24 04:00')
  written(scenes.mixing.state, 'Maré → Lume Nina Sul → Caio Luz 00:10 00:16')
  for (const [what, element, wanted] of [
    ['what Voltar ao começo is, because it does not wait', button(screen.player, 'Voltar ao começo')!, 'Voltar ao começo'],
    ['why the bar waits', screen.player.querySelector('[role="slider"]')!, 'Espere a troca terminar para avançar ou voltar.'],
  ] as const) {
    const tip = () => screen.place.querySelector<HTMLElement>('[role="tooltip"]:not([hidden])')?.innerText
    element.dispatchEvent(new PointerEvent('pointerover', { bubbles: true }))
    await soon(() => !!tip())
    expect(tip() === wanted, `during a change, the pointer shows ${what}`, tip())
    element.dispatchEvent(new PointerEvent('pointerout', { bubbles: true }))
  }
  screen.close()
}

/** Lightness, strength and hue of a color, as a person sees them (OKLCH). */
function seen(color: number[]) {
  const [r, g, b] = color.map(value => value / 255).map(v => v <= 0.04045 ? v / 12.92 : ((v + 0.055) / 1.055) ** 2.4)
  const l = Math.cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b)
  const m = Math.cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b)
  const s = Math.cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b)
  const x = 1.9779984951 * l - 2.428592205 * m + 0.4505937099 * s, y = 0.0259040371 * l + 0.7827717662 * m - 0.808675766 * s
  return { light: 0.2104542553 * l + 0.793617785 * m - 0.0040720468 * s, strong: Math.hypot(x, y), hue: Math.atan2(y, x) * 180 / Math.PI }
}
/** Degrees between two hues, from 0 to 180. */
const between = (one: number, other: number) => Math.abs(((one - other) % 360 + 540) % 360 - 180)

/** The color of each song. It is only read where a person sees it: while the song plays, and in its name during a change. */
export async function testColors(expect: Expect) {
  // The same draws every time, or a problem could not be seen twice.
  const { random } = Math
  let last = 1
  Math.random = () => (last = last * 16807 % 2147483647) / 2147483647
  try {
    const songs = Array.from({ length: 60 }, (_, i): QueuedSong =>
      ({ id: 'color-' + i, name: 'Música ' + i, seconds: 200, ready: true }))
    const playing = (song: QueuedSong, mix?: Playback['mix']): Playback => ({ state: 'playing', song, position: 20, mix })
    const from = (i: number): Partial<RoomState> => ({ playback: playing(songs[i]), queue: songs.slice(i + 1) })
    let screen = open({ blocked: {}, notices: [], playback: playing(songs[0]), queue: [] })
    const color = () => songColor(screen.player)
    function same(wanted: number[], when: string, got = color()) {
      expect(apart(got, wanted) <= 2, `${when}, the song has the color it had before (${wanted.join(', ')})`, got.join(', ') || 'none')
    }

    // The first 30 come one by one, as the app adds them, and the others all at once.
    for (let i = 1; i <= 30; ++i) {
      screen.show({ queue: songs.slice(1, i) })
      await pass(0)
    }
    screen.show(from(0))
    const colors: number[][] = []
    for (const i of songs.keys()) {
      screen.show(from(i))
      colors.push(color())
      await pass(0)
    }
    const looks = colors.map(seen), hues = looks.map(({ hue }) => Math.round(hue))
    expect(new Set(hues).size > 20, 'the colors of 60 songs are many', new Set(hues).size)
    const alike = hues.flatMap((hue, i) => i && between(hue, hues[i - 1]) < 58 ? `${hues[i - 1]} and ${hue}` : [])
    expect(!alike.length, 'two songs added one after the other are at least 60 degrees apart', alike.slice(0, 5))
    const spread = (what: 'light' | 'strong') => Math.max(...looks.map(look => look[what])) - Math.min(...looks.map(look => look[what]))
    expect(spread('light') < 0.02 && spread('strong') < 0.02, 'only the hue changes from song to song', [spread('light'), spread('strong')])
    const tokens = getComputedStyle(document.documentElement)
    for (const name of ['--success', '--danger']) {
      const status = seen(rgb(tokens.getPropertyValue(name))).hue
      const close = hues.filter(hue => between(hue, status) < 43)
      expect(!close.length, `no song is less than 45 degrees from ${name}, at ${Math.round(status)}`, close)
    }

    // What a person may do with the queue.
    screen.show({ ...from(0), playback: { ...playing(songs[0]), state: 'paused' } })
    same(colors[0], 'in a pause')
    screen.show({ queue: songs.slice(1, 3) })
    screen.show({ queue: songs.slice(1, 4) })
    screen.show(from(3))
    same(colors[3], 'after an undo and a redo')
    screen.show({ playback: playing(songs[0]), queue: [songs[5], songs[1], songs[4]] })
    screen.show({ playback: playing(songs[5]), queue: [songs[1], songs[4]] })
    same(colors[5], 'after another order')
    const gaps: number[] = []
    for (let i = 0; i < 8; ++i) {
      const [gone, another] = ['gone-', 'another-'].map(name => ({ ...songs[0], id: name + i }))
      screen.show({ playback: playing(songs[1]), queue: [gone] })
      screen.show({ queue: [] })
      screen.show({ queue: [another] })
      screen.show({ playback: playing(another), queue: [] })
      gaps.push(Math.round(between(seen(color()).hue, hues[1])))
      await pass(0)
    }
    expect(gaps.every(gap => gap >= 58), 'a song added after an undo is at least 60 degrees from the one it follows now', gaps)

    const mix = { to: songs[8], transition: { type: 'crossfade', seconds: 8 }, elapsed: 4, total: 8 } as const
    screen.show({ playback: playing(songs[7], mix), queue: [songs[9]] })
    for (const i of [7, 8]) {
      const name = withText(screen.player, songs[i].name)
      same(colors[i], `during a change, in the name of ${songs[i].name}`, name ? rgb(getComputedStyle(name).color) : [])
    }
    screen.show(from(8))
    same(colors[8], 'alone after the change')

    // The color says which song it is, and nothing else has it.
    const own = getComputedStyle(screen.player.querySelector('[role="slider"]')!).color
    const painted = [...screen.place.querySelectorAll('*')]
      .filter(element => !screen.player.contains(element) || element.closest('button'))
      .filter(element => {
        const { color, backgroundColor, borderTopColor, fill, stroke } = getComputedStyle(element)
        return [color, backgroundColor, borderTopColor, fill, stroke].includes(own)
      })
    expect(!painted.length, 'the queue and the buttons do not have the color of the song', painted.map(element => element.outerHTML.slice(0, 80)))
    expect(!screen.asked().length, 'a color is not an edit', 'an action')
    screen.close()
    screen = open({ blocked: {}, notices: [], queue: [], ...from(8) })
    same(colors[8], 'opening the screen again')
    screen.close()
  } finally { Math.random = random }
}
