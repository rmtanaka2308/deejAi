import { expect, it } from 'vitest'
import { buildWaveformPyramid } from './timelineModel'

it('keeps the lowest and the highest sample of each bucket', () => {
  const raw = new Float32Array([-0.8, 0.2, 0.9, -0.1, -0.4, 0.5, 0.1, -0.3])
  const pyramid = buildWaveformPyramid(raw, [4])
  expect(pyramid.levels[0][0]).toBeCloseTo(-0.8, 5)
  expect(pyramid.levels[0][1]).toBeCloseTo(0.9, 5)
  expect(pyramid.levels[0][2]).toBeCloseTo(-0.4, 5)
  expect(pyramid.levels[0][3]).toBeCloseTo(0.5, 5)
})
