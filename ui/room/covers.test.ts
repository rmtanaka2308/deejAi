import { expect, it } from 'vitest'
import { extractHuesFromRgba, hueDistance, safeHue } from './covers'
import { songColorPairs } from './songColors'

function solid(r: number, g: number, b: number, count = 64) {
  const data = new Uint8ClampedArray(count * 4)
  for (let i = 0; i < count; i++) {
    data[i * 4] = r
    data[i * 4 + 1] = g
    data[i * 4 + 2] = b
    data[i * 4 + 3] = 255
  }
  return data
}

it('extracts one hue from a single-tone cover and avoids status green/red', () => {
  // Pure vivid blue
  const blue = extractHuesFromRgba(solid(30, 80, 230))
  expect(blue).toHaveLength(1)
  expect(blue[0]).toBeGreaterThanOrEqual(215)
  expect(blue[0]).toBeLessThanOrEqual(326)

  // Pure green (~145 deg) and pure red (~29 deg) must be clamped outside forbidden status arcs.
  expect(safeHue(170)).not.toBe(170)
  expect(safeHue(11)).not.toBe(11)
})

it('extracts two distinct hues from a two-tone cover and none from grayscale', () => {
  const left = solid(240, 180, 20, 32) // warm gold (~85 deg)
  const right = solid(50, 100, 240, 32) // blue (~265 deg)
  const both = new Uint8ClampedArray(left.length + right.length)
  both.set(left, 0)
  both.set(right, left.length)
  const hues = extractHuesFromRgba(both)
  expect(hues).toHaveLength(2)
  expect(hueDistance(hues[0], hues[1])).toBeGreaterThanOrEqual(45)

  // Grayscale returns [] so songColors falls back to drawn hues.
  expect(extractHuesFromRgba(solid(120, 120, 120))).toEqual([])
})

it('keeps neighboring songs at least 60 degrees apart even when covers have similar tones', () => {
  const songs = [{ id: 'a' }, { id: 'b' }]
  const pair = songColorPairs(songs, id => id === 'a' ? [90] : [95, 260])
  expect(pair(songs[0]).color).toContain(' 90)')
  // Second song picks its alternate cover hue (260) because 95 is too close to 90.
  expect(pair(songs[1]).color).toContain(' 260)')
})
