// Acceptance tests for the place and the size of the chat (RF-10, #455): what fits in each window.
// Dragging, the keys and the focus need a real page: selfTest/testChatSize.tsx.
import { expect, it } from 'vitest'
import { fitsBeside, most, sizeIn } from './layout'

const window = (width: number, height = 720) => ({ width, height })

it('starts with 300 px under the Sala and 400 px beside it', () => {
  expect(sizeIn('bottom', window(1280))).toBe(300)
  expect(sizeIn('side', window(1280))).toBe(400)
})

it('leaves 280 px of height or 560 px of width to the Sala', () => {
  expect(most('bottom', window(1280))).toBe(440)
  expect(sizeIn('bottom', window(1280), 5000)).toBe(440)
  expect(most('side', window(1280))).toBe(720)
  expect(sizeIn('side', window(1280), 5000)).toBe(720)
})

it('never gets smaller than what the field needs, also in a tiny window', () => {
  expect(sizeIn('bottom', window(1280), 1)).toBe(190)
  expect(sizeIn('side', window(1280), 1)).toBe(340)
  expect(most('bottom', window(320, 300))).toBe(190)
  expect(sizeIn('bottom', window(320, 300), 400)).toBe(190)
})

it('fits beside the Sala from 900 px on', () => {
  expect(fitsBeside(window(899))).toBe(false)
  expect(fitsBeside(window(900))).toBe(true)
  expect(sizeIn('side', window(900), 600)).toBe(340)
})
