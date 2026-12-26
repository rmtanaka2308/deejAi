import { afterEach, expect, it, vi } from 'vitest'
import { createClient } from './commands'
import { createSpectrum, fileSample } from './spectrum'

afterEach(() => void vi.useRealTimers())

// Not the numbers of the real engine, so that the page has to use the ones of the answer.
const stepsPerSecond = 20, bars = 48, unitDb = 0.5, seconds = 240
const edgesHz = Array.from({ length: bars + 1 }, (_, i) => 30 + i * 100)
/** The invented level of a bar, which is different in every bar and changes all the time. */
const byte = (step: number, bar: number) => 100 + bar + Math.round(60 * Math.sin(step / 9))
/** Lets the answers arrive. A timer would wait 15 ms each time on Windows. */
async function settle() { for (let i = 0; i < 20; ++i) await Promise.resolve() }

/** An engine with one song of four minutes, which may still be on its way. */
function setup(rate = 48000) {
  const engine = { state: 'ready' }
  const send = vi.fn(async (text: string) => {
    const { op, mediaId, range } = JSON.parse(text)
    expect([op, mediaId]).toEqual(['readSpectrum', 'a'])
    const steps: number[] = [], first = Math.ceil(range.startSample / rate * stepsPerSecond)
    for (let step = first; step < seconds * stepsPerSecond && step / stepsPerSecond * rate < range.endSample; ++step)
      steps.push(...edgesHz.slice(1).map((_, bar) => byte(step, bar)))
    const ready = { stepsPerSecond, firstStep: first, edgesHz, unitDb, levels: btoa(steps.map(level => String.fromCharCode(level)).join('')) }
    const spectrum = { mediaId, state: engine.state, ...(engine.state === 'ready' && ready) }
    return JSON.stringify({ ok: true, revision: 0, canUndo: false, canRedo: false, spectrum })
  })
  return { engine, send, spectrum: createSpectrum(createClient({ send, listen: () => () => {} }), 'a', rate) }
}
const rate = 48000
/** The levels in dB at a step, which may be between two. */
const levels = (step: number) => {
  const from = Math.floor(step), part = step - from
  return edgesHz.slice(1).map((_, bar) => unitDb * (byte(from, bar) * (1 - part) + byte(from + 1, bar) * part))
}
function check(got: ArrayLike<number> | undefined, step: number) {
  expect(got, `step ${step}`).toHaveLength(bars)
  const furthest = Math.max(...levels(step).map((level, bar) => Math.abs(got![bar] - level)))
  expect(furthest, `step ${step}`).toBeLessThan(0.001)
}

it('plays four minutes with few requests and never runs out of levels', async () => {
  const { send, spectrum } = setup()
  expect(spectrum.at(0)).toBeUndefined()
  await settle()
  for (let frame = 0; frame < seconds * 60 - 60; ++frame) {
    // Sixty drawings per second, most of them between two steps. An answer has a second to arrive.
    const step = frame / 60 * stepsPerSecond
    const got = spectrum.at(step / stepsPerSecond * rate)
    if (frame % 7 === 0 || !got) check(got, step)
    if (frame % 60 === 59) await settle()
  }
  expect(send.mock.calls.length).toBeLessThanOrEqual(10)
  for (const [text] of send.mock.calls) {
    const { startSample, endSample } = JSON.parse(text).range
    expect(endSample - startSample).toBeLessThanOrEqual(40 * rate)
  }
})

it('gives nothing after a jump until the levels of that place arrive', async () => {
  const { send, spectrum } = setup()
  spectrum.at(0)
  await settle()
  expect(spectrum.at(200 * rate)).toBeUndefined()
  await settle()
  check(spectrum.at(200 * rate), 200 * stepsPerSecond)
  const requests = send.mock.calls.length
  check(spectrum.at(rate), stepsPerSecond)
  await settle()
  expect(send).toHaveBeenCalledTimes(requests)
})

it('waits for a song that is not measured yet without asking all the time', async () => {
  vi.useFakeTimers()
  const { engine, send, spectrum } = setup()
  const draw = async (frames: number) => {
    for (let i = 0; i < frames; ++i) {
      spectrum.at(0)
      await vi.advanceTimersByTimeAsync(1000 / 60)
    }
  }
  engine.state = 'pending'
  send.mockRejectedValueOnce(new Error('The page is reloading'))
  await draw(300)
  expect(spectrum.at(0)).toBeUndefined()
  expect(send.mock.calls.length).toBeGreaterThan(2)
  expect(send.mock.calls.length).toBeLessThanOrEqual(12)
  engine.state = 'ready'
  await draw(120)
  check(spectrum.at(0), 0)
})

it('stops asking for a song that cannot be measured', async () => {
  vi.useFakeTimers()
  const { engine, send, spectrum } = setup()
  engine.state = 'none'
  for (let second = 0; second < 5; ++second) {
    expect(spectrum.at(0)).toBeUndefined()
    await vi.advanceTimersByTimeAsync(1000)
  }
  expect(send).toHaveBeenCalledTimes(1)
})

it('counts in the rate of the project, from the start of the song to its end', async () => {
  const { send, spectrum } = setup(44100)
  spectrum.at(200 * 44100)
  await settle()
  check(spectrum.at(200 * 44100), 200 * stepsPerSecond)
  spectrum.at(seconds * 44100 - 1)
  await settle()
  expect(spectrum.at(seconds * 44100 - 1)).toHaveLength(bars)
  spectrum.at(seconds * 44100)
  await settle()
  expect(spectrum.at(seconds * 44100)).toBeUndefined()
  const requests = send.mock.calls.length
  expect(spectrum.at(-1)).toBeUndefined()
  expect(send).toHaveBeenCalledTimes(requests)
})

it('finds the place in the file of a song that is cut at the start and plays at another speed', async () => {
  // Enters at 100 s of the project, 40 s into the file, 4% slower. After 10 s, 9.6 s of the file were heard.
  const song = { startSample: 100 * rate, sourceOffsetSamples: 40 * rate, speed: 0.96 }
  expect(fileSample(song, 100 * rate)).toBe(40 * rate)
  expect(fileSample(song, 110 * rate)).toBeCloseTo(49.6 * rate, 3)
  const { spectrum } = setup()
  spectrum.at(fileSample(song, 110 * rate))
  await settle()
  check(spectrum.at(fileSample(song, 110 * rate)), 49.6 * stepsPerSecond)
})

it('retries a piece whose request never answers instead of leaving it blank forever', async () => {
  vi.useFakeTimers()
  const { send, spectrum } = setup()
  let resolveLate!: (value: string) => void
  send.mockReturnValueOnce(new Promise(resolve => { resolveLate = resolve }))
  expect(spectrum.at(0)).toBeUndefined()
  // Before the timeout, asking again does not spawn a second concurrent request.
  await vi.advanceTimersByTimeAsync(2000)
  expect(spectrum.at(0)).toBeUndefined()
  expect(send).toHaveBeenCalledTimes(1)

  await vi.advanceTimersByTimeAsync(15_000)
  expect(spectrum.at(0)).toBeUndefined()
  await settle()
  expect(send).toHaveBeenCalledTimes(2)
  check(spectrum.at(0), 0)

  // A late ready response for another piece that arrived after timeout is still used.
  let resolveSecond!: (value: string) => void
  send.mockReturnValueOnce(new Promise(resolve => { resolveSecond = resolve }))
  send.mockReturnValueOnce(new Promise(() => {}))
  expect(spectrum.at(60 * rate)).toBeUndefined()
  await vi.advanceTimersByTimeAsync(15_000)
  expect(spectrum.at(60 * rate)).toBeUndefined()
  const realAnswer = await setup().send(JSON.stringify({ op: 'readSpectrum', mediaId: 'a', range: { startSample: 60 * rate, endSample: 90 * rate } }))
  resolveSecond(realAnswer)
  await settle()
  check(spectrum.at(60 * rate), 60 * stepsPerSecond)
  resolveLate('')
})
