// Acceptance tests for the two ways of changing songs: one press cuts, and two quick ones ask for a transition (#247).
// Here the clock is false. What needs a real page, as the focus and the keys, is in selfTest/testPlayNow.ts.
import { afterEach, beforeEach, expect, it, vi } from 'vitest'
import { scenes } from './scenes'
import type { RoomAction, RoomState, SongChange } from './state'
import { next, playNow, show } from './testing'

beforeEach(() => { vi.useFakeTimers() })
afterEach(() => { vi.useRealTimers() })
const wait = (ms: number) => vi.advanceTimersByTime(ms)

const { state } = scenes.first
const lume = playNow('Lume'), pulso = playNow('Pulso')
const play = (songId: string, change: SongChange): RoomAction => ({ type: 'playSong', songId, change })
const buttons: [string, (change: SongChange) => RoomAction][] = [
  [next, change => ({ type: 'next', change })],
  [lume, change => play('lume', change)],
]

it.each(buttons)('cuts with one press, 250 ms later at most: %s', (name, action) => {
  const page = show(state)
  page.press(name)
  expect(page.asked()).toEqual([])
  wait(250)
  expect(page.asked()).toEqual([action('cut')])
  wait(5000)
  expect(page.asked()).toEqual([])
})

it.each(buttons)('asks for one transition with two quick presses, and never for a cut: %s', (name, action) => {
  for (const gap of [0, 100, 200]) {
    const page = show(state)
    page.press(name)
    wait(gap)
    page.press(name)
    // There is nothing left to wait for.
    expect(page.asked()).toEqual([action('transition')])
    // Neither does a third one do more.
    page.press(name)
    wait(5000)
    expect(page.asked()).toEqual([])
  }
})

it('does not change songs again when the second press is late, wherever it falls', () => {
  // After the cut the list moves up, so the next song is under a mouse that did not move.
  for (const [first, second] of [[next, next], [lume, lume], [lume, pulso]]) {
    const page = show(state)
    page.press(first)
    wait(300)
    expect(page.asked()).toHaveLength(1)
    // 450 ms after the first press, as a slow double click of the system.
    wait(150)
    page.press(second)
    wait(5000)
    expect(page.asked()).toEqual([])
    page.press(second)
    wait(250)
    expect(page.asked()).toHaveLength(1)
  }
})

it('plays only the last song when two are pressed one after the other', () => {
  const page = show(state)
  page.press(lume)
  wait(100)
  page.press(pulso)
  wait(5000)
  expect(page.asked()).toEqual([play('pulso', 'cut')])
})

it('tells the two ways in the name of each button, and under the mouse without repeating the song', () => {
  const page = show(state)
  expect(page.button(next).props['data-tip']).toBe(next)
  expect(page.button(lume).props['data-tip']).toBe('Tocar agora. Duas vezes, com transição.')
})

it('says why a song or Próxima cannot play now, and then asks for nothing', () => {
  const reading = 'Esta música ainda está sendo lida.', started = 'A troca já começou.'
  const [brisa, second, third] = state.queue
  const blocked: RoomState = {
    ...state, blocked: { next: started },
    // Moving a song and playing it are blocked by different reasons.
    queue: [{ ...brisa, blocked: 'Não dá para mover.' }, { ...second, ready: false, playBlocked: reading }, third],
  }
  const page = show(blocked)
  for (const [name, reason] of [[next, started], [lume, reading]]) {
    expect(page.button(name).props).toMatchObject({ 'aria-disabled': true, 'data-tip': reason })
    expect(page.explanation(name)).toBe(reason)
    page.press(name)
    wait(5000)
    expect(page.asked()).toEqual([])
  }
  for (const [name, id] of [[playNow('Brisa'), 'brisa'], [pulso, 'pulso']]) {
    page.press(name)
    wait(5000)
    expect(page.asked()).toEqual([play(id, 'cut')])
  }
})
