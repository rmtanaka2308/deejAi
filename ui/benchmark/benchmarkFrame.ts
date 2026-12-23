import type { ViewportState } from '../timeline/timelineCoords'
import type { TimelineClip, TimelineModel } from '../timeline/timelineModel'
import {
  COLORS,
  type DrawClip,
  drawRoundedRect,
  FONT_BODY,
  hexToRgba,
  type RenderFrameMetrics,
  renderTimelineFrame,
} from '../timeline/timelineRenderer'

function drawWaveform(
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

// The control: a slow way to draw the clips, which the benchmark must reject.
const drawHeavyClip: DrawClip = (ctx, clip, { x, y, width, height }) => {
  ctx.save()
  ctx.shadowColor = 'rgba(0, 0, 0, 0.6)'
  ctx.shadowBlur = 10
  drawRoundedRect(ctx, x, y, width, height, 5)
  ctx.fillStyle = hexToRgba(clip.color, COLORS.clipBgAlpha)
  ctx.fill()
  ctx.lineWidth = 1.5
  ctx.strokeStyle = clip.color
  ctx.stroke()
  ctx.restore()
  return drawWaveform(ctx, clip, x, width, y + 14, height - 16)
}

/** One frame of the timeline, or of the control, with a badge that names the scenario. */
export function renderBenchmarkFrame(
  ctx: CanvasRenderingContext2D,
  dataset: TimelineModel,
  viewport: ViewportState,
  dpr: number,
  { playheadBeat, heavyControl = false, statusLabel }: {
    playheadBeat: number
    heavyControl?: boolean
    statusLabel: string
  },
): RenderFrameMetrics {
  const metrics = renderTimelineFrame(ctx, dataset, viewport, dpr,
    heavyControl ? { playheadBeat, drawHidden: true, drawClip: drawHeavyClip } : { playheadBeat })

  ctx.save()
  ctx.font = `600 11px ${FONT_BODY}`
  const badgeW = ctx.measureText(statusLabel).width + 16
  const badgeX = viewport.viewWidthPx - badgeW - 8
  drawRoundedRect(ctx, badgeX, 6, badgeW, 22, 4)
  ctx.fillStyle = hexToRgba(COLORS.surfaceBase, 0.88)
  ctx.fill()
  ctx.strokeStyle = heavyControl ? COLORS.danger : COLORS.action
  ctx.lineWidth = 1
  ctx.stroke()
  ctx.fillStyle = COLORS.textPrimary
  ctx.textBaseline = 'middle'
  ctx.fillText(statusLabel, badgeX + 8, 17)
  ctx.restore()

  return metrics
}
