import {
  beatToX,
  chooseMipmapLevel,
  computeGridTicks,
  formatBarClock,
  getTimelineWidthPx,
  getTrackAreaHeightPx,
  getVisibleTrackRange,
  HEADER_WIDTH_PX,
  isClipVisible,
  RULER_HEIGHT_PX,
  TRACK_HEIGHT_PX,
  ViewportState,
} from './timelineCoords'
import { TimelineClip, TimelineDataset } from '../benchmark/timelineData'

export interface RenderOptions {
  playheadBeat: number
  heavyControl?: boolean
  statusLabel?: string
}

export interface RenderFrameMetrics {
  visibleClips: number
  drawnClips: number
  waveformPoints: number
}

const COLORS = {
  surfaceBase: '#0c1522',
  surfacePanel: '#142336',
  surfaceRaised: '#213650',
  textPrimary: '#f3f7ff',
  textSecondary: '#b6c9df',
  borderControl: '#8aa5c0',
  borderDivider: '#324860',
  action: '#87d6ff',
  focus: '#fff09b',
  danger: '#ff9caa',
  warning: '#ffd28b',
  laneAlt: '#101c2d',
  clipBgAlpha: 0.22,
  clipMutedAlpha: 0.1,
} as const

const FONT_BODY = '"Segoe UI", system-ui, sans-serif'
const FONT_NUMBER = 'Consolas, monospace'

const rgbaCache = new Map<string, string>()

function hexToRgba(hex: string, alpha: number): string {
  const key = `${hex}_${alpha}`
  const cached = rgbaCache.get(key)
  if (cached) return cached
  const clean = hex.replace('#', '')
  const r = parseInt(clean.slice(0, 2), 16)
  const g = parseInt(clean.slice(2, 4), 16)
  const b = parseInt(clean.slice(4, 6), 16)
  const value = `rgba(${r}, ${g}, ${b}, ${alpha})`
  rgbaCache.set(key, value)
  return value
}

function drawRoundedRect(
  ctx: CanvasRenderingContext2D,
  x: number,
  y: number,
  w: number,
  h: number,
  radius: number,
): void {
  const r = Math.min(radius, w * 0.5, h * 0.5)
  ctx.beginPath()
  ctx.moveTo(x + r, y)
  ctx.lineTo(x + w - r, y)
  ctx.quadraticCurveTo(x + w, y, x + w, y + r)
  ctx.lineTo(x + w, y + h - r)
  ctx.quadraticCurveTo(x + w, y + h, x + w - r, y + h)
  ctx.lineTo(x + r, y + h)
  ctx.quadraticCurveTo(x, y + h, x, y + h - r)
  ctx.lineTo(x, y + r)
  ctx.quadraticCurveTo(x, y, x + r, y)
  ctx.closePath()
}

function drawWaveformOptimized(
  ctx: CanvasRenderingContext2D,
  clip: TimelineClip,
  clipX: number,
  clipWidth: number,
  waveTop: number,
  waveHeight: number,
  visibleLeft: number,
  visibleRight: number,
): number {
  const { rawSamples, levels, bucketSizes } = clip.waveform
  const sampleCount = rawSamples.length
  const midY = waveTop + waveHeight * 0.5
  const halfHeight = waveHeight * 0.44
  const drawStartX = Math.max(clipX, visibleLeft)
  const drawEndX = Math.min(clipX + clipWidth, visibleRight)
  const drawWidth = Math.max(0, drawEndX - drawStartX)
  if (drawWidth <= 0.5) return 0

  const samplesPerPixel = sampleCount / Math.max(1, clipWidth)
  const levelIndex = chooseMipmapLevel(samplesPerPixel, bucketSizes)

  ctx.strokeStyle = clip.muted ? hexToRgba(clip.color, 0.45) : clip.color
  ctx.fillStyle = clip.muted ? hexToRgba(clip.color, 0.18) : hexToRgba(clip.color, 0.34)
  ctx.lineWidth = 1

  if (levelIndex === -1) {
    // High zoom: draw individual raw samples visible in the viewport.
    const startFrac = Math.max(0, (drawStartX - clipX) / clipWidth)
    const endFrac = Math.min(1, (drawEndX - clipX) / clipWidth)
    const startIdx = Math.max(0, Math.floor(startFrac * sampleCount) - 1)
    const endIdx = Math.min(sampleCount - 1, Math.ceil(endFrac * sampleCount) + 1)
    const points = Math.max(0, endIdx - startIdx + 1)
    if (points <= 1) return 0

    ctx.beginPath()
    for (let i = startIdx; i <= endIdx; i++) {
      const px = clipX + (i / (sampleCount - 1)) * clipWidth
      const py = midY - rawSamples[i] * halfHeight
      if (i === startIdx) ctx.moveTo(px, py)
      else ctx.lineTo(px, py)
    }
    ctx.stroke()
    return points
  }

  // Normal / wide zoom: draw precomputed min/max peaks aligned to pixel columns.
  const pairs = levels[levelIndex]
  const bucketCount = pairs.length / 2
  const startPixel = Math.floor(drawStartX)
  const endPixel = Math.ceil(drawEndX)
  const columnCount = endPixel - startPixel
  if (columnCount <= 0) return 0

  ctx.beginPath()
  let drawn = 0
  for (let px = startPixel; px < endPixel; px++) {
    const t0 = Math.max(0, (px - clipX) / clipWidth)
    const t1 = Math.min(1, (px + 1 - clipX) / clipWidth)
    const b0 = Math.min(bucketCount - 1, Math.floor(t0 * bucketCount))
    const b1 = Math.min(bucketCount - 1, Math.max(b0, Math.floor(t1 * bucketCount)))
    let min = pairs[b0 * 2]
    let max = pairs[b0 * 2 + 1]
    for (let b = b0 + 1; b <= b1; b++) {
      const lo = pairs[b * 2]
      const hi = pairs[b * 2 + 1]
      if (lo < min) min = lo
      if (hi > max) max = hi
    }
    const yTop = midY - max * halfHeight
    const yBot = midY - min * halfHeight
    const x = px + 0.5
    ctx.moveTo(x, yTop)
    ctx.lineTo(x, Math.max(yTop + 1, yBot))
    drawn += 2
  }
  ctx.stroke()
  return drawn
}

function drawWaveformUnoptimized(
  ctx: CanvasRenderingContext2D,
  clip: TimelineClip,
  clipX: number,
  clipWidth: number,
  waveTop: number,
  waveHeight: number,
): number {
  // Deliberately skips mipmaps and viewport clipping while adding shadows and double passes.
  const raw = clip.waveform.rawSamples
  const midY = waveTop + waveHeight * 0.5
  const halfHeight = waveHeight * 0.44
  const step = 4
  let points = 0
  ctx.save()
  ctx.shadowColor = clip.color
  ctx.shadowBlur = 8
  ctx.strokeStyle = clip.color
  ctx.lineWidth = 1.25
  ctx.beginPath()
  for (let i = 0; i < raw.length; i += step) {
    const px = clipX + (i / (raw.length - 1)) * clipWidth
    const py = midY - raw[i] * halfHeight
    if (i === 0) ctx.moveTo(px, py)
    else ctx.lineTo(px, py)
    points++
  }
  ctx.stroke()
  ctx.restore()
  return points
}

function drawFadeHandles(
  ctx: CanvasRenderingContext2D,
  clip: TimelineClip,
  clipX: number,
  clipY: number,
  clipWidth: number,
  clipHeight: number,
  pixelsPerBeat: number,
): void {
  if (clipWidth < 36) return
  ctx.strokeStyle = hexToRgba(COLORS.textPrimary, 0.48)
  ctx.lineWidth = 1
  if (clip.fadeInBeats > 0) {
    const fadeW = Math.min(clipWidth * 0.4, clip.fadeInBeats * pixelsPerBeat)
    if (fadeW > 4) {
      ctx.beginPath()
      ctx.moveTo(clipX, clipY + clipHeight - 1)
      ctx.lineTo(clipX + fadeW, clipY + 1)
      ctx.stroke()
    }
  }
  if (clip.fadeOutBeats > 0) {
    const fadeW = Math.min(clipWidth * 0.4, clip.fadeOutBeats * pixelsPerBeat)
    if (fadeW > 4) {
      ctx.beginPath()
      ctx.moveTo(clipX + clipWidth - fadeW, clipY + 1)
      ctx.lineTo(clipX + clipWidth, clipY + clipHeight - 1)
      ctx.stroke()
    }
  }
}

export function renderTimelineFrame(
  ctx: CanvasRenderingContext2D,
  dataset: TimelineDataset,
  viewport: ViewportState,
  dpr: number,
  options: RenderOptions,
): RenderFrameMetrics {
  const heavyControl = options.heavyControl === true
  const viewW = viewport.viewWidthPx
  const viewH = viewport.viewHeightPx
  const timelineW = getTimelineWidthPx(viewW, HEADER_WIDTH_PX)
  const trackAreaH = getTrackAreaHeightPx(viewH, RULER_HEIGHT_PX)
  const visibleStartBeat = viewport.scrollBeat
  const visibleEndBeat = viewport.scrollBeat + timelineW / viewport.pixelsPerBeat
  const visibleRange = getVisibleTrackRange(viewport.scrollY, trackAreaH, dataset.trackCount, TRACK_HEIGHT_PX)

  ctx.setTransform(dpr, 0, 0, dpr, 0, 0)
  ctx.fillStyle = COLORS.surfaceBase
  ctx.fillRect(0, 0, viewW, viewH)

  const gridTicks = computeGridTicks(
    viewport.scrollBeat,
    viewport.pixelsPerBeat,
    timelineW,
    dataset.totalBeats,
  )

  // Clip timeline region so horizontal scrolling stops cleanly behind track headers.
  ctx.save()
  ctx.beginPath()
  ctx.rect(HEADER_WIDTH_PX, RULER_HEIGHT_PX, timelineW, trackAreaH)
  ctx.clip()

  const firstTrackToDraw = heavyControl ? 0 : visibleRange.first
  const lastTrackToDraw = heavyControl ? dataset.trackCount - 1 : visibleRange.last

  // 1. Track lane backgrounds.
  for (let t = firstTrackToDraw; t <= lastTrackToDraw; t++) {
    const laneY = RULER_HEIGHT_PX + t * TRACK_HEIGHT_PX - viewport.scrollY
    ctx.fillStyle = t % 2 === 0 ? COLORS.surfaceBase : COLORS.laneAlt
    ctx.fillRect(HEADER_WIDTH_PX, laneY, timelineW, TRACK_HEIGHT_PX)
    ctx.fillStyle = COLORS.borderDivider
    ctx.fillRect(HEADER_WIDTH_PX, laneY + TRACK_HEIGHT_PX - 1, timelineW, 1)
  }

  // 2. Vertical bar/beat grid lines.
  ctx.lineWidth = 1
  for (let i = 0; i < gridTicks.length; i++) {
    const tick = gridTicks[i]
    const x = Math.round(tick.x) + 0.5
    ctx.strokeStyle = tick.isBar ? COLORS.borderDivider : hexToRgba(COLORS.borderDivider, 0.45)
    ctx.beginPath()
    ctx.moveTo(x, RULER_HEIGHT_PX)
    ctx.lineTo(x, viewH)
    ctx.stroke()
  }

  // 3. Clips and waveforms.
  let visibleClips = 0
  let drawnClips = 0
  let waveformPoints = 0
  ctx.font = `600 11px ${FONT_BODY}`
  ctx.textBaseline = 'middle'

  for (let t = firstTrackToDraw; t <= lastTrackToDraw; t++) {
    const track = dataset.tracks[t]
    const laneY = RULER_HEIGHT_PX + t * TRACK_HEIGHT_PX - viewport.scrollY
    const clipY = laneY + 4
    const clipH = TRACK_HEIGHT_PX - 8
    const trackVisible = t >= visibleRange.first && t <= visibleRange.last

    for (let c = 0; c < track.clips.length; c++) {
      const clip = track.clips[c]
      const inHorizView = isClipVisible(clip.startBeat, clip.durationBeats, visibleStartBeat, visibleEndBeat)
      if (trackVisible && inHorizView) visibleClips++
      if (!heavyControl && !inHorizView) continue

      const clipX = beatToX(clip.startBeat, viewport.scrollBeat, viewport.pixelsPerBeat, HEADER_WIDTH_PX)
      const clipW = Math.max(2, clip.durationBeats * viewport.pixelsPerBeat)
      drawnClips++

      if (heavyControl) {
        ctx.save()
        ctx.shadowColor = 'rgba(0, 0, 0, 0.6)'
        ctx.shadowBlur = 10
        drawRoundedRect(ctx, clipX, clipY, clipW, clipH, 5)
        ctx.fillStyle = hexToRgba(clip.color, COLORS.clipBgAlpha)
        ctx.fill()
        ctx.lineWidth = 1.5
        ctx.strokeStyle = clip.color
        ctx.stroke()
        ctx.restore()
        waveformPoints += drawWaveformUnoptimized(ctx, clip, clipX, clipW, clipY + 14, clipH - 16)
      } else {
        const bgAlpha = clip.muted ? COLORS.clipMutedAlpha : COLORS.clipBgAlpha
        ctx.fillStyle = hexToRgba(clip.color, bgAlpha)
        if (clipW >= 8) {
          drawRoundedRect(ctx, clipX, clipY, clipW, clipH, 4)
          ctx.fill()
          ctx.strokeStyle = clip.selected ? COLORS.focus : hexToRgba(clip.color, 0.78)
          ctx.lineWidth = clip.selected ? 2 : 1
          ctx.stroke()
        } else {
          ctx.fillRect(clipX, clipY, clipW, clipH)
          ctx.strokeStyle = hexToRgba(clip.color, 0.72)
          ctx.lineWidth = 1
          ctx.strokeRect(clipX + 0.5, clipY + 0.5, Math.max(1, clipW - 1), clipH - 1)
        }

        const headerH = clipW >= 30 ? 14 : 2
        const waveTop = clipY + headerH
        const waveH = Math.max(8, clipH - headerH - 2)
        waveformPoints += drawWaveformOptimized(
          ctx,
          clip,
          clipX,
          clipW,
          waveTop,
          waveH,
          HEADER_WIDTH_PX,
          viewW,
        )
        drawFadeHandles(ctx, clip, clipX, clipY, clipW, clipH, viewport.pixelsPerBeat)
      }

      if (clipW >= 44) {
        const labelX = Math.max(clipX + 6, HEADER_WIDTH_PX + 4)
        const maxLabelW = clipX + clipW - 6 - labelX
        if (maxLabelW >= 18) {
          ctx.save()
          ctx.beginPath()
          ctx.rect(labelX, clipY + 1, maxLabelW, 14)
          ctx.clip()
          ctx.fillStyle = clip.muted ? COLORS.textSecondary : COLORS.textPrimary
          ctx.fillText(clip.muted ? `${clip.name} (Sem som)` : clip.name, labelX, clipY + 8)
          ctx.restore()
        }
      }
    }
  }

  // Playhead line over clips with dark outline for contrast against bright waveforms.
  const playheadX = beatToX(options.playheadBeat, viewport.scrollBeat, viewport.pixelsPerBeat, HEADER_WIDTH_PX)
  if (playheadX >= HEADER_WIDTH_PX - 2 && playheadX <= viewW + 2) {
    ctx.strokeStyle = COLORS.surfaceBase
    ctx.lineWidth = 4
    ctx.beginPath()
    ctx.moveTo(playheadX, RULER_HEIGHT_PX)
    ctx.lineTo(playheadX, viewH)
    ctx.stroke()
    ctx.strokeStyle = COLORS.focus
    ctx.lineWidth = 1.5
    ctx.beginPath()
    ctx.moveTo(playheadX, RULER_HEIGHT_PX)
    ctx.lineTo(playheadX, viewH)
    ctx.stroke()
  }

  ctx.restore()

  // 4. Fixed left track headers (300 px per design spec, compact 52 px rows for 32 tracks).
  ctx.save()
  ctx.beginPath()
  ctx.rect(0, RULER_HEIGHT_PX, HEADER_WIDTH_PX, trackAreaH)
  ctx.clip()
  ctx.fillStyle = COLORS.surfacePanel
  ctx.fillRect(0, RULER_HEIGHT_PX, HEADER_WIDTH_PX, trackAreaH)

  ctx.textBaseline = 'middle'
  for (let t = visibleRange.first; t <= visibleRange.last; t++) {
    const track = dataset.tracks[t]
    const laneY = RULER_HEIGHT_PX + t * TRACK_HEIGHT_PX - viewport.scrollY
    ctx.fillStyle = t % 2 === 0 ? COLORS.surfacePanel : '#17283d'
    ctx.fillRect(0, laneY, HEADER_WIDTH_PX, TRACK_HEIGHT_PX)

    // Color indicator stripe.
    ctx.fillStyle = track.color
    ctx.fillRect(0, laneY + 2, 4, TRACK_HEIGHT_PX - 4)

    // Track title.
    ctx.font = `600 13px ${FONT_BODY}`
    ctx.fillStyle = COLORS.textPrimary
    ctx.fillText(track.name, 14, laneY + TRACK_HEIGHT_PX * 0.5)

    // Compact Mute / Solo indicator chips.
    const btnY = laneY + 12
    const btnH = 28
    const btnW = 34
    const muteX = HEADER_WIDTH_PX - 86
    const soloX = HEADER_WIDTH_PX - 46

    drawRoundedRect(ctx, muteX, btnY, btnW, btnH, 5)
    ctx.fillStyle = track.muted ? COLORS.danger : COLORS.surfaceRaised
    ctx.fill()
    ctx.strokeStyle = track.muted ? COLORS.danger : COLORS.borderControl
    ctx.lineWidth = 1
    ctx.stroke()
    ctx.font = `600 12px ${FONT_BODY}`
    ctx.fillStyle = track.muted ? COLORS.surfaceBase : COLORS.textPrimary
    ctx.fillText('M', muteX + 12, btnY + btnH * 0.5)

    drawRoundedRect(ctx, soloX, btnY, btnW, btnH, 5)
    ctx.fillStyle = track.solo ? COLORS.warning : COLORS.surfaceRaised
    ctx.fill()
    ctx.strokeStyle = track.solo ? COLORS.warning : COLORS.borderControl
    ctx.lineWidth = 1
    ctx.stroke()
    ctx.fillStyle = track.solo ? COLORS.surfaceBase : COLORS.textPrimary
    ctx.fillText('S', soloX + 13, btnY + btnH * 0.5)

    ctx.fillStyle = COLORS.borderDivider
    ctx.fillRect(0, laneY + TRACK_HEIGHT_PX - 1, HEADER_WIDTH_PX, 1)
  }
  ctx.restore()

  // Divider between track headers and timeline.
  ctx.fillStyle = COLORS.borderControl
  ctx.fillRect(HEADER_WIDTH_PX - 1, 0, 1, viewH)

  // 5. Fixed top ruler.
  ctx.fillStyle = COLORS.surfaceRaised
  ctx.fillRect(0, 0, viewW, RULER_HEIGHT_PX)
  ctx.fillStyle = COLORS.borderControl
  ctx.fillRect(0, RULER_HEIGHT_PX - 1, viewW, 1)

  // Top-left project clock & metadata.
  ctx.fillStyle = COLORS.surfacePanel
  ctx.fillRect(0, 0, HEADER_WIDTH_PX - 1, RULER_HEIGHT_PX - 1)
  ctx.font = `600 13px ${FONT_NUMBER}`
  ctx.fillStyle = COLORS.textPrimary
  ctx.textBaseline = 'middle'
  ctx.fillText(formatBarClock(options.playheadBeat, dataset.bpm), 12, RULER_HEIGHT_PX * 0.5)
  ctx.font = `400 11px ${FONT_BODY}`
  ctx.fillStyle = COLORS.textSecondary
  ctx.fillText(`${dataset.trackCount} faixas · ${dataset.clipCount} clipes`, 156, RULER_HEIGHT_PX * 0.5)

  // Ruler ticks clipped to timeline width.
  ctx.save()
  ctx.beginPath()
  ctx.rect(HEADER_WIDTH_PX, 0, timelineW, RULER_HEIGHT_PX)
  ctx.clip()
  ctx.font = `600 11px ${FONT_NUMBER}`
  ctx.textBaseline = 'middle'
  for (let i = 0; i < gridTicks.length; i++) {
    const tick = gridTicks[i]
    const x = Math.round(tick.x) + 0.5
    ctx.strokeStyle = tick.isBar ? COLORS.borderControl : COLORS.borderDivider
    ctx.beginPath()
    ctx.moveTo(x, tick.isBar ? 14 : 24)
    ctx.lineTo(x, RULER_HEIGHT_PX - 1)
    ctx.stroke()
    ctx.fillStyle = tick.isBar ? COLORS.textPrimary : COLORS.textSecondary
    ctx.fillText(tick.label, tick.x + 5, 13)
  }

  // Playhead triangle on ruler.
  if (playheadX >= HEADER_WIDTH_PX - 8 && playheadX <= viewW + 8) {
    ctx.beginPath()
    ctx.moveTo(playheadX - 6, 4)
    ctx.lineTo(playheadX + 6, 4)
    ctx.lineTo(playheadX, 16)
    ctx.closePath()
    ctx.fillStyle = COLORS.focus
    ctx.fill()
    ctx.strokeStyle = COLORS.surfaceBase
    ctx.lineWidth = 1.5
    ctx.stroke()
  }
  ctx.restore()

  // Small benchmark badge in the top-right corner of the ruler (only shown during benchmark runs).
  if (options.statusLabel) {
    ctx.save()
    ctx.font = `600 11px ${FONT_BODY}`
    const textW = ctx.measureText(options.statusLabel).width
    const badgeW = textW + 16
    const badgeX = viewW - badgeW - 8
    drawRoundedRect(ctx, badgeX, 6, badgeW, 22, 4)
    ctx.fillStyle = hexToRgba(COLORS.surfaceBase, 0.88)
    ctx.fill()
    ctx.strokeStyle = heavyControl ? COLORS.danger : COLORS.action
    ctx.lineWidth = 1
    ctx.stroke()
    ctx.fillStyle = COLORS.textPrimary
    ctx.textBaseline = 'middle'
    ctx.fillText(options.statusLabel, badgeX + 8, 17)
    ctx.restore()
  }

  return { visibleClips, drawnClips, waveformPoints }
}
