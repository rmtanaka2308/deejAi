// Acceptance tests for wiring the Sala visualizer bars to real spectrum data in LiveRoom (RF-30, RF-39, RNF-02, #206).
import { act, type ReactNode } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import type { Transport } from '../commands'
import type { Request, Response, RoomSound, RoomStatus, SongSpectrum } from '../contract.generated'
import { LiveRoom } from './LiveRoom'
import type { RoomAction } from './state'

// Keep the real Room, Player, createBars, createRoom and createSpectrum; only record Room's `act` and stub
// unrelated UI chrome that needs a full browser DOM (dialogs, tooltips, chat dock).
let roomAct: ((action: RoomAction) => void) | undefined
vi.mock('./Room', async load => {
  const real = await load<typeof import('./Room')>()
  return {
    ...real,
    Room(props: Parameters<typeof real.Room>[0]) {
      roomAct = props.act
      return real.Room(props)
    },
  }
})
vi.mock('../commandTransport', () => ({
  nativeTransport: { send: async () => '', listen: () => () => {} },
}))
vi.mock('../components/ChatDock', () => ({ ChatDock: ({ children }: { children: ReactNode }) => <>{children}</> }))
vi.mock('../components/SaveQuestion', () => ({ SaveQuestion: () => null }))
vi.mock('../components/VersionQuestion', () => ({ VersionQuestion: () => null }))
vi.mock('./Tip', () => ({ Tip: () => null }))

const rate = 48000
const width = 600
const height = 200
const fps = 60
const frameMs = 1000 / fps
const ok = { ok: true, revision: 0, canUndo: false, canRedo: false } as const

const barsCount = 48
const stepsPerSecond = 30
const unitDb = 0.5
// Log-spaced band edges from 30 Hz to 16 kHz, matching the engine's layout.
const edgesHz = Array.from({ length: barsCount + 1 }, (_, i) => 30 * (16000 / 30) ** (i / barsCount))

type DrawnBar = { color: string, x: number, y: number, w: number, h: number }
type SpectrumProvider = (mediaId: string, range: { startSample: number, endSample: number }) => SongSpectrum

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

function encodeSpectrum(
  mediaId: string,
  range: { startSample: number, endSample: number },
  levelAt: (seconds: number, bar: number) => number,
  durationSeconds = 180,
): SongSpectrum {
  const firstStep = Math.ceil(range.startSample / rate * stepsPerSecond)
  const bytes: number[] = []
  for (let step = firstStep; step < durationSeconds * stepsPerSecond && step / stepsPerSecond * rate < range.endSample; ++step) {
    const sec = step / stepsPerSecond
    for (let bar = 0; bar < barsCount; ++bar)
      bytes.push(Math.max(0, Math.min(255, Math.round(levelAt(sec, bar) / unitDb))))
  }
  return {
    mediaId, state: 'ready', stepsPerSecond, firstStep, edgesHz, unitDb,
    levels: btoa(bytes.map(b => String.fromCharCode(b)).join('')),
  }
}

function createFakeDom(motionFast = '140ms') {
  let time = 0
  let nextFrameId = 1
  const pending = new Map<number, FrameRequestCallback>()
  let scheduledTotal = 0
  let currentColor = ''
  let frameBars: DrawnBar[] = []
  let pendingRects: Omit<DrawnBar, 'color'>[] = []
  let mountedCanvas = false

  const fakeContext = {
    setTransform() {},
    clearRect() { frameBars = [] },
    beginPath() { pendingRects = [] },
    rect(x: number, y: number, w: number, h: number) { pendingRects.push({ x, y, w, h }) },
    createLinearGradient() {
      let picked = ''
      return {
        addColorStop(_offset: number, color: string) { if (!picked) picked = color },
        toString: () => picked,
      }
    },
    set fillStyle(value: string | { toString(): string }) { currentColor = typeof value === 'string' ? value : value.toString() },
    get fillStyle() { return currentColor },
    fill() {
      for (const rect of pendingRects) frameBars.push({ ...rect, color: currentColor })
      pendingRects = []
    },
  }

  const events = {
    addEventListener() {},
    removeEventListener() {},
  }

  function makeElement(tagName: string): any {
    const tag = tagName.toUpperCase()
    const el: any = {
      ...events,
      nodeType: 1,
      tagName: tag,
      ownerDocument: fakeDoc,
      parentElement: null,
      parentNode: null,
      style: {},
      children: [] as any[],
      appendChild(child: any) {
        child.parentElement = el
        child.parentNode = el
        el.children.push(child)
        if (child.tagName === 'CANVAS') mountedCanvas = true
        return child
      },
      insertBefore(child: any, ref: any) {
        child.parentElement = el
        child.parentNode = el
        const idx = el.children.indexOf(ref)
        if (idx >= 0) el.children.splice(idx, 0, child)
        else el.children.push(child)
        if (child.tagName === 'CANVAS') mountedCanvas = true
        return child
      },
      removeChild(child: any) {
        const idx = el.children.indexOf(child)
        if (idx >= 0) el.children.splice(idx, 1)
        child.parentElement = null
        child.parentNode = null
        return child
      },
      setAttribute() {},
      removeAttribute() {},
      getAttribute: () => null,
      closest: () => null,
      querySelector: () => null,
      querySelectorAll: () => [],
      getBoundingClientRect: () => new FakeDOMRect(0, 0, width, height),
      ...(tag === 'CANVAS' && {
        width, height, clientWidth: width, clientHeight: height,
        getContext: () => fakeContext,
      }),
    }
    return el
  }

  const fakeDoc: any = Object.assign(new EventTarget(), {
    nodeType: 9,
    visibilityState: 'visible',
    activeElement: null,
    body: null as any,
    documentElement: null as any,
    createElement: makeElement,
    createElementNS: (_ns: string, tag: string) => makeElement(tag),
    createTextNode: (nodeValue: string) => ({ nodeType: 3, nodeValue, parentNode: null }),
    createTreeWalker: () => ({ currentNode: null, nextNode: () => false }),
    createRange: () => ({ selectNodeContents() {}, getBoundingClientRect: () => new FakeDOMRect() }),
  })
  fakeDoc.body = makeElement('BODY')
  fakeDoc.documentElement = makeElement('HTML')

  const cssVars: Record<string, string> = {
    '--motion-fast': motionFast,
    '--song-lightness': '0.72',
    '--song-strength': '0.15',
  }

  vi.stubGlobal('IS_REACT_ACT_ENVIRONMENT', true)
  vi.stubGlobal('Element', class {})
  vi.stubGlobal('NodeFilter', { SHOW_TEXT: 4 })
  vi.stubGlobal('DOMRect', FakeDOMRect)
  vi.stubGlobal('ResizeObserver', FakeResizeObserver)
  vi.stubGlobal('devicePixelRatio', 1)
  vi.stubGlobal('document', fakeDoc)
  vi.stubGlobal('window', { HTMLIFrameElement: class {}, Element, ...events })
  vi.stubGlobal('addEventListener', events.addEventListener)
  vi.stubGlobal('removeEventListener', events.removeEventListener)
  vi.stubGlobal('getComputedStyle', () => ({ getPropertyValue: (name: string) => cssVars[name] ?? '' }))
  vi.stubGlobal('requestAnimationFrame', (cb: FrameRequestCallback) => {
    ++scheduledTotal
    const id = nextFrameId++
    pending.set(id, cb)
    return id
  })
  vi.stubGlobal('cancelAnimationFrame', (id: number) => { pending.delete(id) })

  function stepFrame() {
    const callbacks = [...pending.values()]
    pending.clear()
    time += frameMs
    for (const cb of callbacks) cb(time)
    return [...frameBars]
  }

  async function runFrames(count: number) {
    let last: DrawnBar[] = []
    for (let i = 0; i < count; ++i) {
      await act(async () => { await vi.advanceTimersByTimeAsync(frameMs) })
      last = stepFrame()
    }
    return last
  }

  function setVisibility(state: 'visible' | 'hidden') {
    fakeDoc.visibilityState = state
    fakeDoc.dispatchEvent(new Event('visibilitychange'))
  }

  return {
    container: makeElement('DIV') as Element,
    hasCanvas: () => mountedCanvas,
    lastBars: () => [...frameBars],
    scheduledTotal: () => scheduledTotal,
    pendingCount: () => pending.size,
    stepFrame,
    runFrames,
    setVisibility,
  }
}

function createFakeEngine(initialRoom: RoomStatus, spectrum: SpectrumProvider) {
  const listeners = new Set<{ event: string, receive(text: string): void }>()
  const asked: Request[] = []
  let room = initialRoom
  let sample = 0
  let onRoomAction: ((action: Extract<Request, { op: 'room' }>['action']) => void) | undefined

  const emit = (next: RoomStatus) => {
    room = next
    const text = JSON.stringify(next)
    listeners.forEach(l => l.event === 'roomChanged' && l.receive(text))
  }

  const transport: Transport = {
    async send(text) {
      const request: Request = JSON.parse(text)
      asked.push(request)
      if (request.op === 'readChat')
        return JSON.stringify({ ...ok, chat: { revision: 1, agents: [], askFirst: false, turns: [] } })
      if (request.op === 'readRoom')
        return JSON.stringify({ ...ok, room })
      if (request.op === 'readTransport')
        return JSON.stringify({
          ...ok,
          transport: { state: room.playback?.state ?? 'stopped', sample, sampleRate: rate, output: 'ready' },
        })
      if (request.op === 'seek') {
        sample = request.sample
        return JSON.stringify({
          ...ok,
          transport: { state: room.playback?.state ?? 'stopped', sample, sampleRate: rate, output: 'ready' },
        })
      }
      if (request.op === 'room') {
        onRoomAction?.(request.action)
        return JSON.stringify({ ...ok, room })
      }
      if (request.op === 'readSpectrum')
        return JSON.stringify({ ...ok, spectrum: spectrum(request.mediaId, request.range) })
      const fallback: Response = { ...ok }
      return JSON.stringify(fallback)
    },
    listen(event, receive) {
      const entry = { event, receive }
      listeners.add(entry)
      return () => { listeners.delete(entry) }
    },
  }

  return {
    transport,
    asked,
    emit,
    setSample(next: number) { sample = next },
    setRoom(next: RoomStatus) { room = next },
    onAction(fn: typeof onRoomAction) { onRoomAction = fn },
    spectrumRequests: (mediaId?: string) =>
      asked.filter((r): r is Extract<Request, { op: 'readSpectrum' }> =>
        r.op === 'readSpectrum' && (mediaId === undefined || r.mediaId === mediaId)),
    transportRequests: () => asked.filter(r => r.op === 'readTransport'),
  }
}

const songSound = (mediaId: string, overrides: Partial<RoomSound> = {}): RoomSound => ({
  mediaId, startSample: 0, sourceOffsetSamples: 0, speed: 1, volume: [[0, 0]], ...overrides,
})

const maxBarHeight = (bars: DrawnBar[], fromX: number, toX: number) =>
  bars.filter(b => b.x + b.w / 2 >= fromX * width && b.x + b.w / 2 <= toX * width)
    .reduce((max, b) => Math.max(max, b.h), 0) / height

const ceilingBars = (bars: DrawnBar[]) => bars.filter(b => b.y <= 1 && b.h > 2)
const floorBars = (bars: DrawnBar[]) => bars.filter(b => b.y + b.h >= height - 1 && b.h > 2)

beforeEach(() => {
  vi.useFakeTimers()
  roomAct = undefined
})

afterEach(() => {
  vi.useRealTimers()
  vi.unstubAllGlobals()
})

describe('LiveRoom bars wired to real spectrum (#206)', () => {
  it('follows the real spectrum while playing, during a change with both songs (volume and bass), and after seek, next, previous and playSong', async () => {
    const dom = createFakeDom('140ms')
    // m1: low bands (0..11) in 0..60 s, high bands (36..47) in 60..120 s.
    // m2: high bands (36..47) everywhere. m3: mid bands (18..29) everywhere.
    const spectrum: SpectrumProvider = (mediaId, range) => {
      if (mediaId === 'm1') return encodeSpectrum(mediaId, range, (sec, bar) => (sec < 60 ? bar < 12 : bar >= 36) ? 60 : 0)
      if (mediaId === 'm2') return encodeSpectrum(mediaId, range, (_sec, bar) => bar >= 36 ? 60 : 0)
      return encodeSpectrum(mediaId, range, (_sec, bar) => bar >= 18 && bar < 30 ? 60 : 0)
    }

    const s1 = { id: 's1', name: 'Maré', seconds: 120 }
    const s2 = { id: 's2', name: 'Lume', seconds: 120 }
    const s3 = { id: 's3', name: 'Brisa', seconds: 120 }
    const base: RoomStatus = {
      revision: 1, blocked: {}, notices: [],
      queue: [{ ...s2, ready: true }, { ...s3, ready: true }],
      playback: {
        state: 'playing', song: s1, startSample: 0, endSample: 120 * rate, changeSample: 112 * rate,
        sound: songSound('m1'),
      },
    }

    const engine = createFakeEngine(base, spectrum)
    engine.setSample(10 * rate)
    const root = createRoot(dom.container)
    await act(async () => {
      root.render(<LiveRoom transport={engine.transport} />)
      await vi.advanceTimersByTimeAsync(100)
    })

    expect(dom.hasCanvas(), 'LiveRoom mounts the bars canvas').toBe(true)

    // 1. Playing s1 at 10 s: low bars on the left only.
    let drawn = await dom.runFrames(40)
    expect(maxBarHeight(drawn, 0, 0.25)).toBeGreaterThan(0.4)
    expect(maxBarHeight(drawn, 0.75, 1)).toBeLessThan(0.05)

    // 2. Seek to 80 s: high bars on the right only.
    await act(async () => {
      roomAct!({ type: 'seek', songId: 's1', seconds: 80 })
      await vi.advanceTimersByTimeAsync(100)
    })
    drawn = await dom.runFrames(45)
    expect(maxBarHeight(drawn, 0.75, 1)).toBeGreaterThan(0.4)
    expect(maxBarHeight(drawn, 0, 0.25)).toBeLessThan(0.05)

    // 3. During a change: both songs drawn (s1 leaving at ceiling, s2 coming in at floor).
    // Place s1 in its low-frequency region (14 s, halfway through the 8..20 s change) with bass cut (-48 dB below 180 Hz), and s2 loud on highs.
    engine.setSample(14 * rate)
    await act(async () => {
      engine.emit({
        ...base, revision: 2,
        queue: [{ ...s3, ready: true }],
        playback: {
          state: 'playing', song: s1, startSample: 0, endSample: 20 * rate, changeSample: 8 * rate,
          sound: songSound('m1', {
            volume: [[8 * rate, 0], [20 * rate, 0]],
            bass: { belowHz: 180, points: [[8 * rate, -48], [20 * rate, -48]] },
          }),
          mix: {
            to: s2, type: 'bassSwap', startSample: 8 * rate, endSample: 20 * rate,
            sound: songSound('m2', { startSample: 8 * rate, volume: [[8 * rate, 0], [20 * rate, 0]] }),
          },
        },
      })
      await vi.advanceTimersByTimeAsync(100)
    })
    drawn = await dom.runFrames(90)
    // Incoming s2 (floor, high frequencies) is visible; s1's bass below 180 Hz is cut by -48 dB so its left ceiling bars are suppressed.
    expect(maxBarHeight(floorBars(drawn), 0.75, 1)).toBeGreaterThan(0.15)
    expect(maxBarHeight(ceilingBars(drawn), 0, 0.15)).toBeLessThan(0.05)

    // Lift the bass cut on s1: now s1's low ceiling bars appear alongside s2's floor bars.
    await act(async () => {
      engine.emit({
        ...base, revision: 3,
        queue: [{ ...s3, ready: true }],
        playback: {
          state: 'playing', song: s1, startSample: 0, endSample: 20 * rate, changeSample: 8 * rate,
          sound: songSound('m1', { volume: [[8 * rate, 0], [20 * rate, 0]] }),
          mix: {
            to: s2, type: 'crossfade', startSample: 8 * rate, endSample: 20 * rate,
            sound: songSound('m2', { startSample: 8 * rate, volume: [[8 * rate, 0], [20 * rate, 0]] }),
          },
        },
      })
      await vi.advanceTimersByTimeAsync(100)
    })
    drawn = await dom.runFrames(60)
    expect(maxBarHeight(ceilingBars(drawn), 0, 0.25)).toBeGreaterThan(0.15)
    expect(maxBarHeight(floorBars(drawn), 0.75, 1)).toBeGreaterThan(0.15)

    // 4. Próxima (next -> s2), Voltar (previous -> s1), and playSong (s3 from queue).
    engine.onAction(action => {
      if (action.kind === 'next') {
        engine.setSample(20 * rate)
        engine.setRoom({
          ...base, revision: 4, queue: [{ ...s3, ready: true }],
          playback: {
            state: 'playing', song: s2, startSample: 20 * rate, endSample: 140 * rate, changeSample: 132 * rate,
            sound: songSound('m2', { startSample: 20 * rate }),
          },
        })
      } else if (action.kind === 'previous') {
        engine.setSample(5 * rate)
        engine.setRoom({
          ...base, revision: 5,
          playback: {
            state: 'playing', song: s1, startSample: 0, endSample: 120 * rate, changeSample: 112 * rate,
            sound: songSound('m1'),
          },
        })
      } else if (action.kind === 'playSong' && action.songId === 's3') {
        engine.setSample(30 * rate)
        engine.setRoom({
          ...base, revision: 6, queue: [{ ...s2, ready: true }],
          playback: {
            state: 'playing', song: s3, startSample: 30 * rate, endSample: 150 * rate, changeSample: 142 * rate,
            sound: songSound('m3', { startSample: 30 * rate }),
          },
        })
      }
    })

    await act(async () => { roomAct!({ type: 'next', change: 'cut' }); await vi.advanceTimersByTimeAsync(100) })
    drawn = await dom.runFrames(45)
    expect(maxBarHeight(floorBars(drawn), 0.75, 1)).toBeGreaterThan(0.4)

    await act(async () => { roomAct!({ type: 'previous' }); await vi.advanceTimersByTimeAsync(100) })
    drawn = await dom.runFrames(45)
    expect(maxBarHeight(floorBars(drawn), 0, 0.25)).toBeGreaterThan(0.4)
    expect(maxBarHeight(floorBars(drawn), 0.75, 1)).toBeLessThan(0.05)

    await act(async () => { roomAct!({ type: 'playSong', songId: 's3', change: 'cut' }); await vi.advanceTimersByTimeAsync(100) })
    drawn = await dom.runFrames(45)
    expect(maxBarHeight(floorBars(drawn), 0.35, 0.65)).toBeGreaterThan(0.4)
    expect(maxBarHeight(floorBars(drawn), 0, 0.2)).toBeLessThan(0.05)

    act(() => root.unmount())
  })

  it('reads the right part of the original file for another speed and source offset, and draws nothing before startSample', async () => {
    const dom = createFakeDom('140ms')
    // m1 has high energy ONLY around 49.6 s (48..52 s) of the original file; silence everywhere else.
    // m2 has high energy everywhere in the file (to verify nothing is drawn before mix.sound.startSample).
    const spectrum: SpectrumProvider = (mediaId, range) => {
      if (mediaId === 'm1') return encodeSpectrum(mediaId, range, (sec, bar) => sec >= 48 && sec <= 52 && bar >= 36 ? 60 : 0)
      return encodeSpectrum(mediaId, range, (_sec, bar) => bar < 12 ? 60 : 0)
    }

    const s1 = { id: 's1', name: 'Maré', seconds: 120 }
    const s2 = { id: 's2', name: 'Lume', seconds: 120 }
    // Enters at 10 s of the project, 40 s into the file, speed 0.96. At project 20 s -> 40 + 10 * 0.96 = 49.6 s.
    const initial: RoomStatus = {
      revision: 1, blocked: {}, notices: [], queue: [{ ...s2, ready: true }],
      playback: {
        state: 'playing', song: s1, startSample: 10 * rate, endSample: 130 * rate, changeSample: 120 * rate,
        sound: songSound('m1', { startSample: 10 * rate, sourceOffsetSamples: 40 * rate, speed: 0.96 }),
      },
    }

    const engine = createFakeEngine(initial, spectrum)
    engine.setSample(20 * rate)
    const root = createRoot(dom.container)
    await act(async () => {
      root.render(<LiveRoom transport={engine.transport} />)
      await vi.advanceTimersByTimeAsync(100)
    })

    expect(dom.hasCanvas()).toBe(true)
    let drawn = await dom.runFrames(45)
    expect(maxBarHeight(drawn, 0.75, 1)).toBeGreaterThan(0.4)
    expect(maxBarHeight(drawn, 0, 0.25)).toBeLessThan(0.05)

    // Fade change: mix starts at 100 s, but incoming s2's sound starts at 105 s. At 102 s, s2 must draw nothing.
    engine.setSample(102 * rate)
    await act(async () => {
      engine.emit({
        ...initial, revision: 2, queue: [],
        playback: {
          state: 'playing', song: s1, startSample: 10 * rate, endSample: 112 * rate, changeSample: 100 * rate,
          sound: songSound('m1', { startSample: 10 * rate, sourceOffsetSamples: 40 * rate, speed: 0.96 }),
          mix: {
            to: s2, type: 'fade', startSample: 100 * rate, endSample: 112 * rate,
            sound: songSound('m2', { startSample: 105 * rate, sourceOffsetSamples: 20 * rate, speed: 1 }),
          },
        },
      })
      await vi.advanceTimersByTimeAsync(100)
    })
    drawn = await dom.runFrames(45)
    expect(maxBarHeight(floorBars(drawn), 0, 1)).toBeLessThan(0.05)
    expect(engine.spectrumRequests('m2')).toHaveLength(0)

    // Once project sample passes 105 s, s2's low bars appear on the floor.
    engine.setSample(106 * rate)
    await vi.advanceTimersByTimeAsync(100)
    drawn = await dom.runFrames(45)
    expect(maxBarHeight(floorBars(drawn), 0, 0.25)).toBeGreaterThan(0.15)

    act(() => root.unmount())
  })

  it('falls and stops on pause, stays blank while pending or none, and keeps the rest of the screen working', async () => {
    const dom = createFakeDom('140ms')
    let m1State: 'pending' | 'ready' = 'pending'
    const spectrum: SpectrumProvider = (mediaId, range) => {
      if (mediaId === 'm2') return { mediaId, state: 'none' }
      if (m1State === 'pending') return { mediaId, state: 'pending' }
      return encodeSpectrum(mediaId, range, () => 60)
    }

    const s1 = { id: 's1', name: 'Maré', seconds: 120 }
    const s2 = { id: 's2', name: 'Lume', seconds: 120 }
    const initial: RoomStatus = {
      revision: 1, blocked: {}, notices: [], queue: [{ ...s2, ready: true }],
      playback: {
        state: 'playing', song: s1, startSample: 0, endSample: 120 * rate, changeSample: 112 * rate,
        sound: songSound('m1'),
      },
    }

    const engine = createFakeEngine(initial, spectrum)
    engine.setSample(5 * rate)
    const root = createRoot(dom.container)
    await act(async () => {
      root.render(<LiveRoom transport={engine.transport} />)
      await vi.advanceTimersByTimeAsync(100)
    })

    // Pending: no bars drawn, controls still work.
    let drawn = await dom.runFrames(30)
    expect(maxBarHeight(drawn, 0, 1)).toBeLessThan(0.05)

    // Becomes ready: bars appear.
    m1State = 'ready'
    await vi.advanceTimersByTimeAsync(1100)
    drawn = await dom.runFrames(45)
    expect(maxBarHeight(drawn, 0, 1)).toBeGreaterThan(0.4)

    // Pause: bars fall to 0 and stop scheduling frames.
    await act(async () => {
      engine.emit({ ...initial, revision: 2, playback: { ...initial.playback!, state: 'paused' } })
      await vi.advanceTimersByTimeAsync(100)
    })
    drawn = await dom.runFrames(120)
    expect(maxBarHeight(drawn, 0, 1)).toBeLessThan(0.02)
    const framesBefore = dom.scheduledTotal()
    await vi.advanceTimersByTimeAsync(500)
    expect(dom.scheduledTotal()).toBe(framesBefore)

    // Song with state 'none': stays blank, asks only once, and room actions still work.
    await act(async () => {
      engine.emit({
        ...initial, revision: 3, queue: [],
        playback: {
          state: 'playing', song: s2, startSample: 0, endSample: 120 * rate, changeSample: 120 * rate,
          sound: songSound('m2'),
        },
      })
      await vi.advanceTimersByTimeAsync(100)
    })
    drawn = await dom.runFrames(90)
    expect(maxBarHeight(drawn, 0, 1)).toBeLessThan(0.02)
    expect(engine.spectrumRequests('m2')).toHaveLength(1)

    engine.asked.length = 0
    await act(async () => { roomAct!({ type: 'pause' }); await vi.advanceTimersByTimeAsync(50) })
    expect(engine.asked).toContainEqual({ op: 'room', action: { kind: 'pause' } })

    act(() => root.unmount())
  })

  it('reuses one spectrum reader per song without repeating requests every frame, and releases it when the song leaves', async () => {
    const dom = createFakeDom('140ms')
    const spectrum: SpectrumProvider = (mediaId, range) => encodeSpectrum(mediaId, range, () => 55)
    const s1 = { id: 's1', name: 'Maré', seconds: 120 }
    const s2 = { id: 's2', name: 'Lume', seconds: 120 }
    const playing = (revision: number, song: typeof s1, mediaId: string): RoomStatus => ({
      revision, blocked: {}, notices: [], queue: [],
      playback: {
        state: 'playing', song, startSample: 0, endSample: 120 * rate, changeSample: 120 * rate,
        sound: songSound(mediaId),
      },
    })

    const engine = createFakeEngine(playing(1, s1, 'm1'), spectrum)
    engine.setSample(2 * rate)
    const root = createRoot(dom.container)
    await act(async () => {
      root.render(<LiveRoom transport={engine.transport} />)
      await vi.advanceTimersByTimeAsync(100)
    })

    // 60 frames on s1: readSpectrum for m1 is asked once (not every frame).
    await dom.runFrames(60)
    const firstCalls = engine.spectrumRequests('m1').length
    expect(firstCalls).toBeGreaterThanOrEqual(1)
    expect(firstCalls).toBeLessThanOrEqual(2)

    // Switch to s2: s1 leaves the scene and its reader is released.
    await act(async () => {
      engine.emit(playing(2, s2, 'm2'))
      await vi.advanceTimersByTimeAsync(100)
    })
    await dom.runFrames(40)

    // Return to s1: because its old reader was released, it reads m1 again.
    await act(async () => {
      engine.emit(playing(3, s1, 'm1'))
      await vi.advanceTimersByTimeAsync(100)
    })
    await dom.runFrames(15)
    expect(engine.spectrumRequests('m1').length).toBeGreaterThan(firstCalls)

    act(() => root.unmount())
  })

  it('does no per-frame work when the window is hidden or reduced motion is enabled', async () => {
    const spectrum: SpectrumProvider = (mediaId, range) => encodeSpectrum(mediaId, range, () => 60)
    const s1 = { id: 's1', name: 'Maré', seconds: 120 }
    const initial: RoomStatus = {
      revision: 1, blocked: {}, notices: [], queue: [],
      playback: {
        state: 'playing', song: s1, startSample: 0, endSample: 120 * rate, changeSample: 120 * rate,
        sound: songSound('m1'),
      },
    }

    // 1. Hidden window: stops animation frames, spectrum requests and transport polling.
    const dom = createFakeDom('140ms')
    const engine = createFakeEngine(initial, spectrum)
    engine.setSample(5 * rate)
    const root = createRoot(dom.container)
    await act(async () => {
      root.render(<LiveRoom transport={engine.transport} />)
      await vi.advanceTimersByTimeAsync(100)
    })
    const drawn = await dom.runFrames(35)
    expect(maxBarHeight(drawn, 0, 1)).toBeGreaterThan(0.4)

    dom.setVisibility('hidden')
    await vi.advanceTimersByTimeAsync(100)
    const framesHidden = dom.scheduledTotal()
    const spectrumHidden = engine.spectrumRequests().length
    const transportHidden = engine.transportRequests().length
    await vi.advanceTimersByTimeAsync(1000)
    expect(dom.scheduledTotal()).toBe(framesHidden)
    expect(engine.spectrumRequests().length).toBe(spectrumHidden)
    expect(engine.transportRequests().length).toBe(transportHidden)

    dom.setVisibility('visible')
    await vi.advanceTimersByTimeAsync(100)
    expect(dom.scheduledTotal()).toBeGreaterThan(framesHidden)
    act(() => root.unmount())

    // 2. Reduced motion (--motion-fast: 0s): no animation frames and no spectrum requests.
    const calmDom = createFakeDom('0s')
    const calmEngine = createFakeEngine(initial, spectrum)
    calmEngine.setSample(5 * rate)
    const calmRoot = createRoot(calmDom.container)
    await act(async () => {
      calmRoot.render(<LiveRoom transport={calmEngine.transport} />)
      await vi.advanceTimersByTimeAsync(100)
    })
    expect(calmDom.hasCanvas()).toBe(true)
    expect(calmDom.pendingCount()).toBe(0)
    expect(calmDom.scheduledTotal()).toBe(0)
    expect(calmEngine.spectrumRequests()).toHaveLength(0)
    act(() => calmRoot.unmount())
  })
})
