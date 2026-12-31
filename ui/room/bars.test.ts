// Acceptance tests for smooth entry into a song change in the Sala bars visualizer (RF-30, #206).
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { createBars, type Levels, type Scene } from './bars'

const width = 600
const height = 200
const fps = 60
const frameMs = 1000 / fps
const loud = 60
const medium = 46

const tone = (level: number): Levels => Float32Array.from({ length: 48 }, () => level)

type DrawnBar = { color: string, x: number, y: number, w: number, h: number }

class FakeDOMRect {
  left: number
  top: number
  right: number
  bottom: number
  constructor(public x = 0, public y = 0, public width = 0, public height = 0) {
    this.left = x
    this.top = y
    this.right = x + width
    this.bottom = y + height
  }
}

class FakeResizeObserver {
  observe() {}
  disconnect() {}
}

type Frame = { time: number, bars: DrawnBar[] }

function setupHarness(motionFast = '0.15s') {
  let time = 0
  let nextFrameId = 1
  const pending = new Map<number, FrameRequestCallback>()
  let currentColor = ''
  let frameBars: DrawnBar[] = []
  let pendingRects: Omit<DrawnBar, 'color'>[] = []

  const style: Record<string, string> = {
    '--motion-fast': motionFast,
    '--song-a': 'oklch(0.7 0.15 20)',
    '--song-b': 'oklch(0.7 0.15 220)',
  }

  const fakeDoc = Object.assign(new EventTarget(), {
    visibilityState: 'visible',
    createTreeWalker: () => ({ currentNode: null, nextNode: () => false }),
    createRange: () => ({ selectNodeContents() {}, getBoundingClientRect: () => new FakeDOMRect() }),
  })

  const fakeContext = {
    setTransform() {},
    clearRect() {
      frameBars = []
    },
    beginPath() {
      pendingRects = []
    },
    rect(x: number, y: number, w: number, h: number) {
      pendingRects.push({ x, y, w, h })
    },
    createLinearGradient() {
      let picked = ''
      return {
        addColorStop(_offset: number, color: string) {
          if (!picked) picked = color
        },
        toString: () => picked,
      }
    },
    set fillStyle(value: string | { toString(): string }) {
      currentColor = typeof value === 'string' ? value : value.toString()
    },
    get fillStyle() {
      return currentColor
    },
    fill() {
      for (const rect of pendingRects) frameBars.push({ ...rect, color: currentColor })
      pendingRects = []
    },
  }

  const fakeParent = {
    querySelector: () => null,
  }

  const fakeCanvas = {
    width,
    height,
    clientWidth: width,
    clientHeight: height,
    parentElement: fakeParent,
    getContext: () => fakeContext,
    getBoundingClientRect: () => new FakeDOMRect(0, 0, width, height),
  } as unknown as HTMLCanvasElement

  vi.stubGlobal('document', fakeDoc)
  vi.stubGlobal('NodeFilter', { SHOW_TEXT: 4 })
  vi.stubGlobal('DOMRect', FakeDOMRect)
  vi.stubGlobal('ResizeObserver', FakeResizeObserver)
  vi.stubGlobal('devicePixelRatio', 1)
  vi.stubGlobal('getComputedStyle', () => ({ color: 'gray', getPropertyValue: (name: string) => style[name] ?? '' }))
  vi.stubGlobal('requestAnimationFrame', (cb: FrameRequestCallback) => {
    const id = nextFrameId++
    pending.set(id, cb)
    return id
  })
  vi.stubGlobal('cancelAnimationFrame', (id: number) => {
    pending.delete(id)
  })

  const bars = createBars(fakeCanvas)

  function step(): Frame {
    const callbacks = [...pending.values()]
    pending.clear()
    time += frameMs
    for (const cb of callbacks) cb(time)
    return { time, bars: [...frameBars] }
  }

  function stepFor(seconds: number): Frame[] {
    const count = Math.round(seconds * fps)
    const frames: Frame[] = []
    for (let i = 0; i < count; ++i) frames.push(step())
    return frames
  }

  const barsOf = (frame: Frame, colorToken: string) =>
    frame.bars.filter(bar => bar.color.startsWith(style[colorToken].replace(')', ' /')))

  const mainBar = (frame: Frame, colorToken: string) =>
    barsOf(frame, colorToken).reduce<DrawnBar | undefined>((tallest, bar) =>
      !tallest || bar.h > tallest.h ? bar : tallest, undefined)

  return {
    bars,
    step,
    stepFor,
    barsOf,
    mainBar,
    lastFrame: (): Frame => ({ time, bars: [...frameBars] }),
    pendingCount: () => pending.size,
    setMotionFast(value: string) {
      style['--motion-fast'] = value
    },
    stop: () => bars.stop(),
  }
}

const songA = { id: 'mare', color: 'var(--song-a)' }
const songB = { id: 'lume', color: 'var(--song-b)' }

beforeEach(() => {
  vi.useFakeTimers()
})

afterEach(() => {
  vi.useRealTimers()
  vi.unstubAllGlobals()
})

it('centers the lyrics spectrum and colors only the elapsed part, even while paused', () => {
  const h = setupHarness()
  h.bars.show({ playing: true, song: songA, part: 0, progress: 0.25, levels: () => tone(medium) })
  const playing = h.stepFor(0.5).at(-1)!.bars
  expect(playing.length).toBeGreaterThan(0)
  expect(playing.every(b => Math.abs(b.y + b.h / 2 - height / 2) < 0.01)).toBe(true)
  expect(playing.every(b => (b.color === 'gray') === (b.x >= width / 4))).toBe(true)
  h.bars.show({ playing: false, song: songA, part: 0, progress: 1, levels: () => undefined })
  const paused = h.stepFor(2).at(-1)!.bars
  expect(paused.length).toBe(playing.length)
  expect(paused.every(b => b.color !== 'gray' && b.h > 0 && b.h < playing[0].h)).toBe(true)
  h.stop()
})

describe('bars entry and exit transitions (#206)', () => {
  it('lifts the leaving song continuously from the floor when entering a change from a song already playing', () => {
    const h = setupHarness('0.15s')
    const levels: Record<string, Levels> = { mare: tone(medium), lume: tone(0) }
    const scene = (next?: typeof songB, part = 0): Scene => ({
      playing: true,
      song: songA,
      next,
      part,
      levels: id => levels[id],
    })

    h.bars.show(scene())
    const settledFrames = h.stepFor(2.5)
    const before = h.mainBar(settledFrames[settledFrames.length - 1], '--song-a')!
    expect(before).toBeDefined()
    expect(before.y + before.h).toBeCloseTo(height, 1)

    // Enter a change with part stepping like the engine (10 Hz) over 1 second.
    let previous = before
    let maxEdgeJump = 0
    for (let i = 0; i < fps; ++i) {
      if (i % 6 === 0) h.bars.show(scene(songB, i / (4 * fps)))
      const frame = h.step()
      const current = h.mainBar(frame, '--song-a')
      expect(current, `frame ${i}: leaving song bars must not disappear`).toBeDefined()
      const topJump = Math.abs(current!.y - previous.y) / height
      const bottomJump = Math.abs((current!.y + current!.h) - (previous.y + previous.h)) / height
      maxEdgeJump = Math.max(maxEdgeJump, topJump, bottomJump)
      expect(current!.h / height, `frame ${i}: bars must remain visible`).toBeGreaterThan(0.2)
      previous = current!
    }

    expect(maxEdgeJump).toBeLessThan(0.05)
    expect(previous.y).toBeLessThanOrEqual(1)
    expect(previous.y + previous.h).toBeLessThan(before.y + before.h)
    h.stop()
  })

  it('starts the leaving song on the floor and glides up when entering a change without prior voice state', () => {
    const h = setupHarness('0.15s')
    const levels: Record<string, Levels> = { mare: tone(loud), lume: tone(loud) }
    h.bars.show({
      playing: true,
      song: songA,
      next: songB,
      part: 0.25,
      levels: id => levels[id],
    })

    const first = h.step()
    const second = h.step()
    const firstBar = h.mainBar(first, '--song-a')
    const secondBar = h.mainBar(second, '--song-a')
    expect(firstBar, 'first frame must draw the leaving song').toBeDefined()
    expect(secondBar, 'second frame must draw the leaving song').toBeDefined()

    // On the first frames after entering a change, the leaving song must still be rising from the floor,
    // not snapped directly to the ceiling (y === 0).
    expect(firstBar!.y).toBeGreaterThan(height * 0.25)
    expect(secondBar!.y).toBeGreaterThan(height * 0.25)
    expect(secondBar!.y + secondBar!.h).toBeGreaterThan(height * 0.75)

    // And subsequent frames continue lifting smoothly towards the ceiling (measured by the lift factor
    // y / (height - h) === 1 - hanging, independent of the 30 ms audio attack from zero).
    const liftFactor = (bar: DrawnBar) => (height - bar.h > 1 ? bar.y / (height - bar.h) : 1)
    let previous = liftFactor(firstBar!)
    let maxJump = 0
    let lastBar = secondBar!
    for (let i = 0; i < fps; ++i) {
      const frame = h.step()
      const current = h.mainBar(frame, '--song-a')!
      expect(current).toBeDefined()
      const factor = liftFactor(current)
      maxJump = Math.max(maxJump, Math.abs(factor - previous))
      previous = factor
      lastBar = current
    }
    expect(maxJump).toBeLessThan(0.05)
    expect(lastBar.y).toBeLessThanOrEqual(1)
    h.stop()
  })

  it('keeps exiting a change smooth, letting the previous song fall while the new song grows', () => {
    const h = setupHarness('0.15s')
    const levels: Record<string, Levels> = { mare: tone(medium), lume: tone(medium) }

    h.bars.show({ playing: true, song: songA, part: 0, levels: id => levels[id] })
    h.stepFor(1.5)
    h.bars.show({ playing: true, song: songA, next: songB, part: 0.75, levels: id => levels[id] })
    const midFrames = h.stepFor(1.5)
    const beforeExitA = h.mainBar(midFrames[midFrames.length - 1], '--song-a')!
    const beforeExitB = h.mainBar(midFrames[midFrames.length - 1], '--song-b')!
    expect(beforeExitA).toBeDefined()
    expect(beforeExitB).toBeDefined()

    // Exit the change: only songB remains active.
    h.bars.show({ playing: true, song: songB, part: 0, levels: id => levels[id] })
    const firstExit = h.step()
    const afterA = h.mainBar(firstExit, '--song-a')
    const afterB = h.mainBar(firstExit, '--song-b')

    // The leaving song does not vanish on the first frame after exit.
    expect(afterA).toBeDefined()
    expect(afterA!.h).toBeGreaterThan(beforeExitA.h * 0.5)

    // The incoming song grows smoothly towards the full height.
    expect(afterB).toBeDefined()
    expect(Math.abs(afterB!.h - beforeExitB.h) / height).toBeLessThan(0.05)

    const endFrames = h.stepFor(1.5)
    const finalB = h.mainBar(endFrames[endFrames.length - 1], '--song-b')!
    expect(finalB.h).toBeGreaterThan(beforeExitB.h)
    h.stop()
  })

  it('switches directly without intermediate animation when reduced motion is enabled', () => {
    const h = setupHarness('0s')
    const levels: Record<string, Levels> = { mare: tone(loud), lume: tone(loud) }

    h.bars.show({ playing: true, song: songA, part: 0, levels: id => levels[id] })
    expect(h.pendingCount()).toBe(0)
    const single = h.mainBar(h.lastFrame(), '--song-a')!
    expect(single).toBeDefined()
    expect(single.y + single.h).toBeCloseTo(height, 1)

    // Enter a change: immediately shows both songs in their final positions, with no animation scheduled.
    h.bars.show({ playing: true, song: songA, next: songB, part: 0.5, levels: id => levels[id] })
    expect(h.pendingCount()).toBe(0)
    const during = h.lastFrame()
    const leavingBar = h.mainBar(during, '--song-a')!
    const incomingBar = h.mainBar(during, '--song-b')!
    expect(leavingBar).toBeDefined()
    expect(incomingBar).toBeDefined()
    expect(leavingBar.y).toBeCloseTo(0, 1)
    expect(incomingBar.y + incomingBar.h).toBeCloseTo(height, 1)

    // Exit a change: immediately switches to the new song on the floor, with no animation scheduled.
    h.bars.show({ playing: true, song: songB, part: 0, levels: id => levels[id] })
    expect(h.pendingCount()).toBe(0)
    const after = h.mainBar(h.lastFrame(), '--song-b')!
    expect(after).toBeDefined()
    expect(after.y + after.h).toBeCloseTo(height, 1)
    expect(h.mainBar(h.lastFrame(), '--song-a')).toBeUndefined()
    h.stop()
  })
})
