import { describe, expect, it } from 'vitest'
import {
  beatToX,
  chooseGridStepBeats,
  chooseMipmapLevel,
  clampPixelsPerBeat,
  clampScrollBeat,
  clampScrollY,
  computeFitAllPixelsPerBeat,
  computeGridTicks,
  formatBarClock,
  getVisibleTrackRange,
  HEADER_WIDTH_PX,
  isClipVisible,
  MAX_PIXELS_PER_BEAT,
  MIN_PIXELS_PER_BEAT,
  TRACK_HEIGHT_PX,
  ViewportState,
  xToBeat,
  zoomAtX,
} from './timelineCoords'

describe('timeline coordinate math', () => {
  it('converts between beats and screen X accurately', () => {
    expect(beatToX(0, 0, 20)).toBe(HEADER_WIDTH_PX)
    expect(beatToX(10, 4, 25)).toBe(HEADER_WIDTH_PX + 150)
    expect(xToBeat(beatToX(37.5, 12.25, 40), 12.25, 40)).toBeCloseTo(37.5, 8)
  })

  it('clamps zoom and scroll offsets to valid ranges', () => {
    expect(clampPixelsPerBeat(0.1)).toBe(MIN_PIXELS_PER_BEAT)
    expect(clampPixelsPerBeat(999)).toBe(MAX_PIXELS_PER_BEAT)
    expect(clampPixelsPerBeat(Number.NaN)).toBe(MIN_PIXELS_PER_BEAT)

    expect(clampScrollBeat(-10, 20, 1000, 512)).toBe(0)
    expect(clampScrollBeat(600, 20, 1000, 512)).toBeCloseTo(462, 6)
    expect(clampScrollBeat(100, 1, 1000, 512)).toBe(0)

    expect(clampScrollY(-20, 500, 32)).toBe(0)
    expect(clampScrollY(5000, 500, 32)).toBe(32 * TRACK_HEIGHT_PX - 500)
    expect(clampScrollY(200, 2000, 10)).toBe(0)
  })

  it('keeps the beat under the anchor X fixed when zooming', () => {
    const state: ViewportState = {
      scrollBeat: 64,
      scrollY: 120,
      pixelsPerBeat: 16,
      viewWidthPx: 1280,
      viewHeightPx: 720,
      totalBeats: 512,
      trackCount: 32,
    }
    const anchorX = 720
    const beatBefore = xToBeat(anchorX, state.scrollBeat, state.pixelsPerBeat)
    const zoomedIn = zoomAtX(state, 64, anchorX)
    const beatAfter = xToBeat(anchorX, zoomedIn.scrollBeat, zoomedIn.pixelsPerBeat)
    expect(zoomedIn.pixelsPerBeat).toBe(64)
    expect(beatAfter).toBeCloseTo(beatBefore, 8)
    expect(zoomedIn.scrollY).toBe(120)
  })

  it('computes fit-all zoom and visible ranges for culling', () => {
    const fitPpb = computeFitAllPixelsPerBeat(512, 980, 0)
    expect(fitPpb * 512).toBeCloseTo(980, 4)

    expect(getVisibleTrackRange(0, 520, 32)).toEqual({ first: 0, last: 10 })
    expect(getVisibleTrackRange(TRACK_HEIGHT_PX * 5 + 10, TRACK_HEIGHT_PX * 3, 32)).toEqual({
      first: 5,
      last: 8,
    })
    expect(getVisibleTrackRange(0, 500, 0)).toEqual({ first: 0, last: -1 })

    expect(isClipVisible(10, 4, 14, 30)).toBe(false)
    expect(isClipVisible(10, 4.1, 14, 30)).toBe(true)
    expect(isClipVisible(30, 5, 14, 30)).toBe(false)
    expect(isClipVisible(12, 4, 14, 30)).toBe(true)
  })

  it('chooses non-overlapping ruler ticks and waveform mipmap levels', () => {
    expect(chooseGridStepBeats(60)).toBe(1)
    expect(chooseGridStepBeats(20)).toBe(4)
    expect(chooseGridStepBeats(2)).toBe(64)

    const ticks = computeGridTicks(0, 20, 800, 64)
    expect(ticks.length).toBeGreaterThan(0)
    expect(ticks[0]).toMatchObject({ beat: 0, label: '1', isBar: true })
    expect(ticks[1]).toMatchObject({ beat: 4, label: '2', isBar: true })

    expect(chooseMipmapLevel(1.5, [4, 16, 64, 256])).toBe(-1)
    expect(chooseMipmapLevel(10, [4, 16, 64, 256])).toBe(0)
    expect(chooseMipmapLevel(120, [4, 16, 64, 256])).toBe(2)
    expect(chooseMipmapLevel(1000, [4, 16, 64, 256])).toBe(3)
  })

  it('formats bar and wall clock display accurately', () => {
    expect(formatBarClock(0, 120)).toBe('001:1 · 0:00.0')
    expect(formatBarClock(128, 120)).toBe('033:1 · 1:04.0')
  })
})
