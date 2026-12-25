// The buttons that change songs right away: one in each row of the queue, and Próxima (#247). Part of testScreen.tsx, for
// the same real page. How long they wait for a second press is in room/PlayNow.test.tsx, where the clock is false.
import { manySongs, scenes } from '../room/scenes'
import type { QueuedSong, RoomAction, RoomState, SongChange } from '../room/state'
import { motion, open, pass, soon, type Expect } from './openRoom'
import { focusOn, pointer } from './testScreen'

export const next = 'Próxima. Duas vezes, com transição.'
export const playNow = (song: string) => `Tocar ${song} agora. Duas vezes, com transição.`

const calm: RoomState = scenes.first.state
const [brisa, lume, pulso] = calm.queue
const { song: mare } = calm.playback!

export async function testPlayNow(expect: Expect) {
  const screen = open(calm)
  const find = (name: string) => [...screen.place.querySelectorAll('button')].find(({ ariaLabel }) => ariaLabel === name)
  const missing = [next, ...calm.queue.map(({ name }) => playNow(name))].filter(name => !find(name))
  if (missing.length) {
    expect(false, 'Próxima and each song of the queue have a button that tells its two ways', 'no ' + missing.join(', no '))
    return screen.close()
  }
  const button = (name: string) => find(name)!
  const middle = (element: Element) => {
    const { left, width, top, height } = element.getBoundingClientRect()
    return { x: left + width / 2, y: top + height / 2 }
  }
  const click = (name: string) => {
    pointer('pointerdown', middle(button(name)))
    pointer('pointerup', middle(button(name)))
  }
  function reach(name: string) {
    focusOn(button(name))
    // A window behind the others, as in the CI, gives the focus without telling the page.
    if (!document.hasFocus()) button(name).dispatchEvent(new FocusEvent('focusin', { bubbles: true }))
  }
  /** Enter on what has the focus. The browser clicks on each keydown, also on the ones of a key that is held. */
  function enter(repeat = false) {
    const at = document.activeElement as HTMLElement
    if (at.dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', repeat, bubbles: true, cancelable: true }))) at.click()
  }
  function focused() {
    const at = document.activeElement
    return !at || at === document.body ? 'nothing' : at.ariaLabel ?? at.textContent
  }
  const spoken = () => screen.place.querySelector('[role="status"]')!.textContent!
  const cases: [string, (change: SongChange) => RoomAction][] = [
    [next, change => ({ type: 'next', change })],
    [playNow('Lume'), change => ({ type: 'playSong', songId: 'lume', change })],
  ]
  /** Everything asked until a late second press would count as a new one. */
  async function asks(wanted: RoomAction[], when: string) {
    await pass(550)
    const asked = JSON.stringify(screen.asked())
    expect(asked === JSON.stringify(wanted), `${when}, the screen asks for ${JSON.stringify(wanted)}`, asked)
  }
  /** How a button looks, whatever draws it. */
  function look(name: string) {
    const { color, backgroundColor, borderColor, opacity } = getComputedStyle(button(name))
    return [button(name).outerHTML, color, backgroundColor, borderColor, opacity].join()
  }

  for (const [name, action] of cases) {
    const short = name.split(/ agora|\./)[0]
    const once: [string, boolean, () => void][] = [
      ['one click on ', true, () => click(name)],
      ['holding Enter on ', false, () => { for (let i = 0; i < 10; ++i) enter(i > 0) }],
    ]
    for (const [how, moves, press] of once) {
      motion(moves)
      reach(name)
      // Something changes with the first press, or it would seem lost.
      const rest = look(name)
      press()
      await soon(() => look(name) !== rest)
      expect(look(name) !== rest, `${short} looks different while it waits for a second press${moves ? '' : ', with less motion'}`, 'the same')
      await asks([action('cut')], how + short)
      expect(look(name) === rest, `${short} goes back to how it was after the wait`, look(name))
    }
    motion()
    for (const [how, press] of [['two quick clicks on ', () => click(name)], ['pressing Enter twice on ', () => enter()]] as const) {
      press()
      press()
      await asks([action('transition')], how + short)
    }
    expect(spoken().includes('Transição para ' + (name === next ? 'Brisa' : 'Lume')),
      `a screen reader hears that the transition of ${short} is on its way`, spoken())

    // What changes in the meantime.
    const reason = 'A troca começa em instantes.'
    enter()
    const last = button(name)
    screen.show({ blocked: { next: reason }, queue: calm.queue.map(song => ({ ...song, playBlocked: reason })) })
    const why = document.getElementById(last.getAttribute('aria-describedby') ?? '')?.textContent
    expect(document.activeElement === last && last.isConnected && last.ariaDisabled === 'true' && why === reason,
      `${short} keeps the focus when it is blocked, and says "${reason}"`, [focused(), last.ariaDisabled, why])
    await asks([], `when ${short} is blocked before the wait ends`)
    screen.show(calm)
  }
  reach(playNow('Lume'))
  enter()
  screen.show({ queue: [brisa, pulso] })
  await asks([], 'when the song leaves the queue before the wait ends')

  // Where the focus goes when the song starts and its row leaves.
  /** What the engine sends with one of the songs playing. */
  const during = (song: QueuedSong, queue: QueuedSong[]): Partial<RoomState> =>
    ({ playback: { state: 'playing', song, position: 0 }, played: [mare], queue })
  function starts(song: QueuedSong, before: QueuedSong[], after: QueuedSong[], wanted: string, when: string) {
    screen.show({ ...calm, played: undefined, queue: before })
    reach(playNow(song.name))
    screen.show(during(song, after))
    expect(focused() === wanted, `${when} starts, the focus goes to "${wanted}"`, focused())
  }
  starts(lume, [brisa, lume, pulso], [brisa, pulso], playNow('Pulso'), 'when a song of the middle')
  starts(pulso, [brisa, lume, pulso], [brisa, lume], playNow('Lume'), 'when the last song')
  starts(lume, [lume], [], 'Fila · 0', 'when the only song')
  // A transition takes a few seconds. The song goes to the front first, and only leaves when it is heard.
  screen.show({ ...calm, played: undefined })
  reach(playNow('Lume'))
  screen.show({ queue: [lume, brisa, pulso] })
  expect(focused() === playNow('Lume'), 'the song keeps the focus when it goes to the front', focused())
  screen.show({ playback: { ...calm.playback!, mix: { to: lume, transition: { type: 'crossfade', seconds: 8 }, elapsed: 0, total: 8 } },
    queue: [brisa, pulso] })
  expect(focused() === playNow('Brisa'), 'when the transition starts, the focus goes to the first song', focused())

  // While the change is on its way, for who asked for it and still hears the other song.
  const at = (change: number): Partial<RoomState> => ({ ...calm, played: undefined, playback: { ...calm.playback!, position: 100, change } })
  for (const moves of [true, false]) {
    motion(moves)
    screen.show(at(230))
    const [far, first, second] = [next, playNow('Brisa'), playNow('Lume')].map(look)
    screen.show(at(104))
    const less = moves ? '' : ', with less motion'
    expect(look(next) !== far && look(playNow('Brisa')) !== first,
      `4 s before a change, Próxima and the first song show that it is coming${less}`, 'the same')
    expect(look(playNow('Lume')) === second, `4 s before a change, the second song looks the same${less}`, look(playNow('Lume')))
  }
  motion()

  // The button is not a place to take the song by.
  screen.show(calm)
  const from = middle(button(playNow('Lume')))
  pointer('pointerdown', from)
  pointer('pointermove', { x: from.x + 20, y: from.y + 60 })
  await pass(20)
  expect(!screen.place.querySelector('.hand'), 'dragging from the button does not take the song', 'it does')
  pointer('pointerup', { x: from.x + 20, y: from.y + 60 })
  screen.close()
  await testMany(expect)
}

/** With 100 songs, and in a narrow window with long names. */
async function testMany(expect: Expect) {
  let drawn = 0
  const hundred = manySongs(100)
  const queue = hundred.queue.map((song, i) => i ? { ...song, get name() { ++drawn; return song.name } } : song)
  const screen = open({ ...hundred, queue })
  const play = (i: number) => screen.place.querySelector<HTMLElement>(`li[data-song="song-${i}"] button`)!
  expect(drawn >= 99, 'the test counts the rows that are drawn', drawn)
  drawn = 0
  play(5).click()
  await pass(300)
  // Its own row, when the wait starts and ends, and the reader may hear its name.
  expect(screen.asked().length === 1 && drawn <= 8, 'playing one of 100 songs draws no other row', `${drawn} names read`)

  for (const width of [1100, 360]) {
    Object.assign(screen.place.style, { right: 'auto', width: width + 'px' })
    screen.show(manySongs(12, true))
    const wrong = Array.from({ length: 12 }, (_, i) => {
      const row = play(i).closest('li')!, [button, number, name] = [play(i), row.querySelector('.number')!, row.querySelector('strong')!]
        .map(element => element.getBoundingClientRect())
      const first = play(0).getBoundingClientRect()
      const ok = button.width >= 34 && button.height >= 34 && button.left === first.left && button.right <= number.left &&
        number.top >= button.top - 1 && number.bottom <= button.bottom + 1 && name.right <= width
      return ok ? '' : `${i + 1}: ${[button, number, name].map(({ left, top, right, bottom }) => [left, top, right, bottom].map(Math.round).join(' ')).join(' / ')}`
    }).filter(Boolean)
    expect(!wrong.length, `with ${width} px, each row starts with its button, right before the number and always in the same column`, wrong)
  }
  screen.close()
}
