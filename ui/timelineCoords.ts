export const HEADER_WIDTH_PX = 300
export const RULER_HEIGHT_PX = 36
export const TRACK_HEIGHT_PX = 52
export const BEATS_PER_BAR = 4
export const MIN_PIXELS_PER_BEAT = 1.5
export const MAX_PIXELS_PER_BEAT = 240

export interface ViewportState {
  scrollBeat: number
  scrollY: number
  pixelsPerBeat: number
  viewWidthPx: number
  viewHeightPx: number
  totalBeats: number
  trackCount: number
}

export interface VisibleTrackRange {
  first: number
  last: number
}

export interface GridTick {
  beat: number
  x: number
  label: string
  isBar: boolean
}

export function getTimelineWidthPx(viewWidthPx: number, headerWidthPx = HEADER_WIDTH_PX): number {
  return Math.max(1, viewWidthPx - headerWidthPx)
}

export function getTrackAreaHeightPx(viewHeightPx: number, rulerHeightPx = RULER_HEIGHT_PX): number {
  return Math.max(1, viewHeightPx - rulerHeightPx)
}

export function beatToX(
  beat: number,
  scrollBeat: number,
  pixelsPerBeat: number,
  headerWidthPx = HEADER_WIDTH_PX,
): number {
  return headerWidthPx + (beat - scrollBeat) * pixelsPerBeat
}

export function xToBeat(
  x: number,
  scrollBeat: number,
  pixelsPerBeat: number,
  headerWidthPx = HEADER_WIDTH_PX,
): number {
  return scrollBeat + (x - headerWidthPx) / pixelsPerBeat
}

export function clampPixelsPerBeat(pixelsPerBeat: number): number {
  if (!Number.isFinite(pixelsPerBeat)) return MIN_PIXELS_PER_BEAT
  return Math.min(MAX_PIXELS_PER_BEAT, Math.max(MIN_PIXELS_PER_BEAT, pixelsPerBeat))
}

export function clampScrollBeat(
  scrollBeat: number,
  pixelsPerBeat: number,
  timelineWidthPx: number,
  totalBeats: number,
): number {
  const visibleBeats = timelineWidthPx / pixelsPerBeat
  const maxScrollBeat = Math.max(0, totalBeats - visibleBeats)
  if (!Number.isFinite(scrollBeat)) return 0
  return Math.min(maxScrollBeat, Math.max(0, scrollBeat))
}

export function clampScrollY(
  scrollY: number,
  trackAreaHeightPx: number,
  trackCount: number,
  trackHeightPx = TRACK_HEIGHT_PX,
): number {
  const totalHeight = trackCount * trackHeightPx
  const maxScrollY = Math.max(0, totalHeight - trackAreaHeightPx)
  if (!Number.isFinite(scrollY)) return 0
  return Math.min(maxScrollY, Math.max(0, scrollY))
}

export function zoomAtX(
  state: ViewportState,
  targetPixelsPerBeat: number,
  anchorX: number,
  headerWidthPx = HEADER_WIDTH_PX,
): ViewportState {
  const nextPpb = clampPixelsPerBeat(targetPixelsPerBeat)
  const timelineWidthPx = getTimelineWidthPx(state.viewWidthPx, headerWidthPx)
  const anchorBeat = xToBeat(anchorX, state.scrollBeat, state.pixelsPerBeat, headerWidthPx)
  const rawScrollBeat = anchorBeat - (anchorX - headerWidthPx) / nextPpb
  return {
    ...state,
    pixelsPerBeat: nextPpb,
    scrollBeat: clampScrollBeat(rawScrollBeat, nextPpb, timelineWidthPx, state.totalBeats),
  }
}

export function computeFitAllPixelsPerBeat(
  totalBeats: number,
  timelineWidthPx: number,
  paddingFraction = 0.02,
): number {
  const usableWidth = Math.max(1, timelineWidthPx * (1 - paddingFraction))
  return clampPixelsPerBeat(usableWidth / Math.max(1, totalBeats))
}

export function getVisibleTrackRange(
  scrollY: number,
  trackAreaHeightPx: number,
  trackCount: number,
  trackHeightPx = TRACK_HEIGHT_PX,
): VisibleTrackRange {
  if (trackCount <= 0) return { first: 0, last: -1 }
  const first = Math.max(0, Math.floor(scrollY / trackHeightPx))
  const last = Math.min(trackCount - 1, Math.floor((scrollY + trackAreaHeightPx) / trackHeightPx))
  return { first, last }
}

export function isClipVisible(
  startBeat: number,
  durationBeats: number,
  visibleStartBeat: number,
  visibleEndBeat: number,
): boolean {
  return startBeat + durationBeats > visibleStartBeat && startBeat < visibleEndBeat
}

export function chooseGridStepBeats(pixelsPerBeat: number, beatsPerBar = BEATS_PER_BAR): number {
  const pixelsPerBar = pixelsPerBeat * beatsPerBar
  if (pixelsPerBeat >= 48) return 1
  if (pixelsPerBar >= 68) return beatsPerBar
  if (pixelsPerBar >= 34) return beatsPerBar * 2
  if (pixelsPerBar >= 17) return beatsPerBar * 4
  if (pixelsPerBar >= 8.5) return beatsPerBar * 8
  return beatsPerBar * 16
}

export function computeGridTicks(
  scrollBeat: number,
  pixelsPerBeat: number,
  timelineWidthPx: number,
  totalBeats: number,
  beatsPerBar = BEATS_PER_BAR,
  headerWidthPx = HEADER_WIDTH_PX,
): GridTick[] {
  const step = chooseGridStepBeats(pixelsPerBeat, beatsPerBar)
  const visibleEndBeat = Math.min(totalBeats, scrollBeat + timelineWidthPx / pixelsPerBeat)
  const firstBeat = Math.max(0, Math.floor(scrollBeat / step) * step)
  const ticks: GridTick[] = []
  for (let beat = firstBeat; beat <= visibleEndBeat + step; beat += step) {
    if (beat < 0 || beat > totalBeats) continue
    const isBar = beat % beatsPerBar === 0
    const bar = Math.floor(beat / beatsPerBar) + 1
    const beatInBar = (beat % beatsPerBar) + 1
    ticks.push({
      beat,
      x: beatToX(beat, scrollBeat, pixelsPerBeat, headerWidthPx),
      label: isBar ? `${bar}` : `${bar}.${beatInBar}`,
      isBar,
    })
  }
  return ticks
}

export function chooseMipmapLevel(samplesPerPixel: number, bucketSizes: readonly number[]): number {
  // Raw samples (-1) are used when zoomed in tightly enough that individual samples matter.
  if (samplesPerPixel <= 2) return -1
  let chosen = 0
  for (let i = 0; i < bucketSizes.length; i++) {
    if (bucketSizes[i] <= samplesPerPixel * 0.75) {
      chosen = i
    }
  }
  return chosen
}

export function formatBarClock(beat: number, bpm: number, beatsPerBar = BEATS_PER_BAR): string {
  const safeBeat = Math.max(0, beat)
  const bar = Math.floor(safeBeat / beatsPerBar) + 1
  const beatInBar = Math.floor(safeBeat % beatsPerBar) + 1
  const totalSeconds = (safeBeat / Math.max(1, bpm)) * 60
  const minutes = Math.floor(totalSeconds / 60)
  const seconds = totalSeconds - minutes * 60
  const barStr = String(bar).padStart(3, '0')
  const secStr = seconds.toFixed(1).padStart(4, '0')
  return `${barStr}:${beatInBar} · ${minutes}:${secStr}`
}
