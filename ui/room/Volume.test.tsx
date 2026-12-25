// Acceptance tests for the volume of the app in the player (#284, RF-05 and RF-30).
// Where it is, how it opens and what Space does need a real page: selfTest/testVolume.tsx.
import { expect, it } from 'vitest'
import { scenes } from './scenes'
import type { RoomState } from './state'
import { show } from './testing'

// 80% of the way. The volume follows the cube of the place, because the ear hears that as even steps.
const at80 = 60 * Math.log10(0.8)
const withVolume = (volumeDb: number, muted = false): RoomState => ({ ...scenes.first.state, output: { volumeDb, muted } })
const mute = 'Silenciar', unmute = 'Tirar do mudo (volta para 80%)'

it('says the volume in Portuguese, after the length of the song, and only when the app can change it', () => {
  const page = show(withVolume(at80))
  expect(page.volume, 'a native slider').toBeDefined()
  expect(page.volume!.props).toMatchObject({ 'aria-label': 'Volume', 'aria-valuetext': '80%', value: 80 })
  expect([page.volume!.props.min, page.volume!.props.max].map(Number)).toEqual([0, 100])
  expect(page.player).toMatch(/ 02:24 04:00 80%$/)
  expect(page.button(mute).props['data-tip']).toBe(mute)
  expect(page.html).toContain('lucide-volume-2')

  const none = show(scenes.first.state)
  expect(none.volume).toBeUndefined()
  expect(none.names).not.toContain(mute)
})

it('is at zero while muted, and tells the volume that comes back', () => {
  const page = show(withVolume(at80, true))
  expect(page.volume?.props).toMatchObject({ 'aria-label': 'Volume', 'aria-valuetext': 'Mudo (volta para 80%)', value: 0 })
  expect(page.button(unmute).props['data-tip']).toBe(unmute)
  expect(page.player).toMatch(/ 04:00 0%$/)
  expect(page.html).toContain('lucide-volume-x')
  expect(page.html).not.toContain('lucide-volume-2')
})

it('mutes without losing the volume, and moving the slider turns the sound on again', () => {
  expect(show(withVolume(at80)).click(mute)).toEqual([{ type: 'setOutputVolume', volumeDb: at80, muted: true }])
  const muted = show(withVolume(at80, true))
  expect(muted.click(unmute)).toEqual([{ type: 'setOutputVolume', volumeDb: at80, muted: false }])
  expect(muted.volume!.move(50)).toEqual([{ type: 'setOutputVolume', volumeDb: expect.closeTo(-18.06, 2), muted: false }])
})

it('goes from silence to 0 dB in steps of 5%, and stays in the place that the person chose', () => {
  const asked = (place: number) => {
    const [action, ...others] = show(withVolume(at80)).volume!.move(place)
    expect(others).toEqual([])
    if (action?.type !== 'setOutputVolume') throw new Error('No volume was asked for')
    return action.volumeDb
  }
  expect(asked(0)).toBe(-120)
  expect(asked(100)).toBe(0)
  expect(Number(show(withVolume(0)).volume!.props.step)).toBe(5)
  let last = -Infinity
  for (let place = 0; place <= 100; place += 5) {
    const volumeDb = asked(place)
    expect(volumeDb).toBeGreaterThan(last)
    expect(show(withVolume(volumeDb)).volume!.props).toMatchObject({ value: place, 'aria-valuetext': place + '%' })
    last = volumeDb
  }
})
