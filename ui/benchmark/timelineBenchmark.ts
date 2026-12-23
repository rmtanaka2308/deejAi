import {
  computeFitAllPixelsPerBeat,
  getTimelineWidthPx,
  HEADER_WIDTH_PX,
  RULER_HEIGHT_PX,
  TRACK_HEIGHT_PX,
  ViewportState,
  zoomAtX,
} from '../timeline/timelineCoords'

export const ORIGINAL_TARGET_MS = 1000 / 60 // 16.6667 ms
export const PASS_THRESHOLD_PCT = 95

export type ScenarioId =
  | 'scroll'
  | 'zoom-cursor'
  | 'fit-all'
  | 'zoomed-in'
  | 'audio-load'
  | 'control-heavy'

export interface ScenarioDefinition {
  id: ScenarioId
  label: string
  description: string
  durationMs: number
  warmupMs: number
  minFrames: number
  maxDurationMs: number
  usesAudioLoad: boolean
  heavyControl: boolean
  expectPass: boolean
}

export const BENCHMARK_SCENARIOS: readonly ScenarioDefinition[] = [
  {
    id: 'scroll',
    label: 'Rolagem horizontal e vertical',
    description: 'Zoom fixo em 24 px/batida com rolagem contínua nas 32 faixas e cursor em movimento.',
    durationMs: 1200,
    warmupMs: 180,
    minFrames: 12,
    maxDurationMs: 4000,
    usesAudioLoad: false,
    heavyControl: false,
    expectPass: true,
  },
  {
    id: 'zoom-cursor',
    label: 'Zoom contínuo no cursor',
    description: 'Oscilação suave de zoom ancorada no cursor, com cursor de reprodução em movimento.',
    durationMs: 1200,
    warmupMs: 180,
    minFrames: 12,
    maxDurationMs: 4000,
    usesAudioLoad: false,
    heavyControl: false,
    expectPass: true,
  },
  {
    id: 'fit-all',
    label: 'Projeto inteiro visível',
    description: 'Todos os 500 clipes visíveis horizontalmente ao mesmo tempo com rolagem vertical.',
    durationMs: 1000,
    warmupMs: 180,
    minFrames: 12,
    maxDurationMs: 4000,
    usesAudioLoad: false,
    heavyControl: false,
    expectPass: true,
  },
  {
    id: 'zoomed-in',
    label: 'Caso aproximado (detalhe da onda)',
    description: 'Zoom alto (160 px/batida) destacando ondas detalhadas durante rolagem horizontal.',
    durationMs: 1000,
    warmupMs: 180,
    minFrames: 12,
    maxDurationMs: 4000,
    usesAudioLoad: false,
    heavyControl: false,
    expectPass: true,
  },
  {
    id: 'audio-load',
    label: 'Interação com carga de áudio simulada',
    description: 'Zoom e rolagem simultâneos com 4 threads C++ simulando DSP de áudio (32 faixas × 4 filtros biquad × 10 passadas @ 48 kHz).',
    durationMs: 1500,
    warmupMs: 220,
    minFrames: 12,
    maxDurationMs: 4500,
    usesAudioLoad: true,
    heavyControl: false,
    expectPass: true,
  },
  {
    id: 'control-heavy',
    label: 'Controle pesado (sem otimizações)',
    description: 'Desativa recorte do que está visível e níveis de detalhe da onda, adiciona sombra em todos os 500 clipes.',
    durationMs: 1200,
    warmupMs: 120,
    minFrames: 8,
    maxDurationMs: 2600,
    usesAudioLoad: false,
    heavyControl: true,
    expectPass: false,
  },
]

export interface TimingStats {
  count: number
  min: number
  mean: number
  p50: number
  p95: number
  p99: number
  max: number
}

export interface ScenarioEvaluation {
  frameDeadlineMs: number
  refreshIntervalMs: number
  refreshRateHz: number
  totalFrames: number
  missedMonitorFrames: number
  missedMonitorPct: number
  missed60HzFrames: number
  missed60HzPct: number
  pctWithinDeadline: number
  rawPctFrameUnder16_7: number
  rawPctFrameAtOrUnder16_7: number
  pctDrawUnder16_7: number
  passed: boolean
  reason: string
}

export interface RunResult {
  runIndex: number
  durationMs: number
  frameIntervalsMs: number[]
  drawCostsMs: number[]
  frameStats: TimingStats
  drawStats: TimingStats
  evaluation: ScenarioEvaluation
  avgVisibleClips: number
  avgDrawnClips: number
  avgWaveformPoints: number
  visibilityStateStart: string
  visibilityStateEnd: string
  hasFocusStart: boolean
  hasFocusEnd: boolean
  windowStateStart?: WindowStateSnapshot
  windowStateEnd?: WindowStateSnapshot
  valid: boolean
}

export interface WindowStateSnapshot {
  visible: boolean
  minimized: boolean
  maximized: boolean
  foreground: boolean
  foregroundSameProcess?: boolean
  clientWidth: number
  clientHeight: number
  windowWidth: number
  windowHeight: number
  dpiScale: number
}

export interface AudioLoadStats {
  enabledDurationMs: number
  blocksProcessed: number
  overruns: number
  avgBlockWorkMs: number
  p95BlockWorkMs: number
  maxBlockWorkMs: number
  budgetMs: number
  dutyCyclePercent: number
  threads: number
  tracksSimulated: number
  filtersPerTrack: number
  dspPasses?: number
}

export interface ScenarioResult {
  id: ScenarioId
  label: string
  description: string
  expectPass: boolean
  heavyControl: boolean
  usesAudioLoad: boolean
  runs: RunResult[]
  aggregateFrameStats: TimingStats
  aggregateDrawStats: TimingStats
  aggregateEvaluation: ScenarioEvaluation
  audioLoadStats?: AudioLoadStats
  allRunsValid: boolean
}

export function percentile(sortedValues: readonly number[], p: number): number {
  if (sortedValues.length === 0) return 0
  if (sortedValues.length === 1) return sortedValues[0]
  const index = (p / 100) * (sortedValues.length - 1)
  const lower = Math.floor(index)
  const upper = Math.ceil(index)
  if (lower === upper) return sortedValues[lower]
  const weight = index - lower
  return sortedValues[lower] * (1 - weight) + sortedValues[upper] * weight
}

export function summarizeSamples(samples: readonly number[]): TimingStats {
  if (samples.length === 0) {
    return { count: 0, min: 0, mean: 0, p50: 0, p95: 0, p99: 0, max: 0 }
  }
  const sorted = [...samples].sort((a, b) => a - b)
  let sum = 0
  for (let i = 0; i < sorted.length; i++) sum += sorted[i]
  return {
    count: sorted.length,
    min: round3(sorted[0]),
    mean: round3(sum / sorted.length),
    p50: round3(percentile(sorted, 50)),
    p95: round3(percentile(sorted, 95)),
    p99: round3(percentile(sorted, 99)),
    max: round3(sorted[sorted.length - 1]),
  }
}

function round3(value: number): number {
  return Math.round(value * 1000) / 1000
}

function round2(value: number): number {
  return Math.round(value * 100) / 100
}

/**
 * Single pass/fail criterion applied identically to every scenario, including heavy control.
 * On displays near 60 Hz (refreshInterval from 15 to 17.5 ms), normal vsync frames jitter around 16.67 ms,
 * so the deadline allows 1.5x the monitor refresh interval (25 ms at 60 Hz) to avoid false
 * failures from rounding while still catching every dropped frame (~33.3 ms).
 * On faster monitors (> 66 Hz, e.g. 180 Hz), normal frames are far below 16.67 ms, so the
 * deadline stays at the exact 16.67 ms budget. Slower monitors cannot show the 16.7 ms goal,
 * so they are inconclusive and never pass. CPU draw cost must always stay under 16.7 ms
 * for at least 95% of frames.
 */
export function evaluateScenario(
  frameIntervalsMs: readonly number[],
  drawCostsMs: readonly number[],
  refreshRateHz: number,
): ScenarioEvaluation {
  const safeRefreshHz = Number.isFinite(refreshRateHz) && refreshRateHz > 0 ? refreshRateHz : 60
  const refreshIntervalMs = 1000 / safeRefreshHz
  const monitorTooSlow = refreshIntervalMs > 17.5
  const near60Hz = refreshIntervalMs >= 15 && !monitorTooSlow
  const frameDeadlineMs = near60Hz ? refreshIntervalMs * 1.5 : ORIGINAL_TARGET_MS
  const totalFrames = frameIntervalsMs.length
  const totalDraws = drawCostsMs.length

  if (totalFrames === 0 || totalDraws === 0) {
    return {
      frameDeadlineMs: round3(frameDeadlineMs),
      refreshIntervalMs: round3(refreshIntervalMs),
      refreshRateHz: round2(safeRefreshHz),
      totalFrames,
      missedMonitorFrames: 0,
      missedMonitorPct: 0,
      missed60HzFrames: 0,
      missed60HzPct: 0,
      pctWithinDeadline: 0,
      rawPctFrameUnder16_7: 0,
      rawPctFrameAtOrUnder16_7: 0,
      pctDrawUnder16_7: 0,
      passed: false,
      reason: 'Nenhum quadro coletado.',
    }
  }

  let missedMonitorFrames = 0
  let missed60HzFrames = 0
  let withinDeadline = 0
  let rawUnder16_7 = 0
  let rawAtOrUnder16_7 = 0
  for (let i = 0; i < totalFrames; i++) {
    const dt = frameIntervalsMs[i]
    if (dt > refreshIntervalMs * 1.5) missedMonitorFrames++
    if (dt > ORIGINAL_TARGET_MS * 1.5) missed60HzFrames++
    if (dt <= frameDeadlineMs) withinDeadline++
    if (dt < 16.7) rawUnder16_7++
    if (dt <= 16.7) rawAtOrUnder16_7++
  }

  let drawsUnder16_7 = 0
  for (let i = 0; i < totalDraws; i++) {
    if (drawCostsMs[i] < 16.7) drawsUnder16_7++
  }

  const pctWithinDeadline = (withinDeadline / totalFrames) * 100
  const pctDrawUnder16_7 = (drawsUnder16_7 / totalDraws) * 100
  const missedMonitorPct = (missedMonitorFrames / totalFrames) * 100
  const missed60HzPct = (missed60HzFrames / totalFrames) * 100
  const rawPctFrameUnder16_7 = (rawUnder16_7 / totalFrames) * 100
  const rawPctFrameAtOrUnder16_7 = (rawAtOrUnder16_7 / totalFrames) * 100

  const passed = !monitorTooSlow && pctWithinDeadline >= PASS_THRESHOLD_PCT && pctDrawUnder16_7 >= PASS_THRESHOLD_PCT
  let reason = 'Aprovado no limite de tempo e no custo de desenho.'
  if (monitorTooSlow) {
    reason = `Inconclusivo: o monitor a ${round2(safeRefreshHz)} Hz não consegue mostrar quadros em 16,7 ms.`
  } else if (pctWithinDeadline < PASS_THRESHOLD_PCT && pctDrawUnder16_7 < PASS_THRESHOLD_PCT) {
    reason = `Reprovado no intervalo (${round2(pctWithinDeadline)}% <= ${round2(frameDeadlineMs)} ms) e no desenho (${round2(pctDrawUnder16_7)}% < 16,7 ms).`
  } else if (pctWithinDeadline < PASS_THRESHOLD_PCT) {
    reason = `Reprovado no intervalo entre quadros (${round2(pctWithinDeadline)}% <= ${round2(frameDeadlineMs)} ms).`
  } else if (pctDrawUnder16_7 < PASS_THRESHOLD_PCT) {
    reason = `Reprovado no custo de desenho (${round2(pctDrawUnder16_7)}% < 16,7 ms).`
  }

  return {
    frameDeadlineMs: round3(frameDeadlineMs),
    refreshIntervalMs: round3(refreshIntervalMs),
    refreshRateHz: round2(safeRefreshHz),
    totalFrames,
    missedMonitorFrames,
    missedMonitorPct: round2(missedMonitorPct),
    missed60HzFrames,
    missed60HzPct: round2(missed60HzPct),
    pctWithinDeadline: round2(pctWithinDeadline),
    rawPctFrameUnder16_7: round2(rawPctFrameUnder16_7),
    rawPctFrameAtOrUnder16_7: round2(rawPctFrameAtOrUnder16_7),
    pctDrawUnder16_7: round2(pctDrawUnder16_7),
    passed,
    reason,
  }
}

export function computeScenarioViewport(
  scenarioId: ScenarioId,
  progress: number,
  runIndex: number,
  baseWidthPx: number,
  baseHeightPx: number,
  totalBeats: number,
  trackCount: number,
): { viewport: ViewportState; playheadBeat: number } {
  const timelineWidthPx = getTimelineWidthPx(baseWidthPx, HEADER_WIDTH_PX)
  const trackAreaHeightPx = Math.max(1, baseHeightPx - RULER_HEIGHT_PX)
  const maxScrollY = Math.max(0, trackCount * TRACK_HEIGHT_PX - trackAreaHeightPx)
  const phase = (progress + runIndex * 0.13) % 1
  const wave = 0.5 - 0.5 * Math.cos(phase * Math.PI * 2)
  const wave2 = 0.5 - 0.5 * Math.sin(phase * Math.PI * 2)
  const fitAllPpb = computeFitAllPixelsPerBeat(totalBeats, timelineWidthPx)

  let viewport: ViewportState = {
    scrollBeat: 0,
    scrollY: 0,
    pixelsPerBeat: 24,
    viewWidthPx: baseWidthPx,
    viewHeightPx: baseHeightPx,
    totalBeats,
    trackCount,
  }

  if (scenarioId === 'scroll') {
    const ppb = 24
    const maxScrollBeat = Math.max(0, totalBeats - timelineWidthPx / ppb)
    viewport = {
      ...viewport,
      pixelsPerBeat: ppb,
      scrollBeat: wave * maxScrollBeat,
      scrollY: wave2 * maxScrollY,
    }
  } else if (scenarioId === 'zoom-cursor') {
    const anchorX = HEADER_WIDTH_PX + timelineWidthPx * 0.42
    const logMin = Math.log(Math.max(fitAllPpb, 1.5))
    const logMax = Math.log(180)
    const targetPpb = Math.exp(logMin + (logMax - logMin) * wave)
    const baseState: ViewportState = {
      ...viewport,
      pixelsPerBeat: 20,
      scrollBeat: 120,
      scrollY: maxScrollY * 0.28,
    }
    viewport = zoomAtX(baseState, targetPpb, anchorX)
  } else if (scenarioId === 'fit-all') {
    viewport = {
      ...viewport,
      pixelsPerBeat: fitAllPpb,
      scrollBeat: 0,
      scrollY: wave * maxScrollY,
    }
  } else if (scenarioId === 'zoomed-in') {
    const ppb = 160
    const maxScrollBeat = Math.max(0, totalBeats - timelineWidthPx / ppb)
    viewport = {
      ...viewport,
      pixelsPerBeat: ppb,
      scrollBeat: (0.1 + 0.75 * wave) * maxScrollBeat,
      scrollY: ((runIndex * 0.23 + wave2 * 0.6) % 1) * maxScrollY,
    }
  } else if (scenarioId === 'audio-load') {
    const anchorX = HEADER_WIDTH_PX + timelineWidthPx * (0.3 + 0.4 * wave2)
    const logMin = Math.log(Math.max(fitAllPpb, 2))
    const logMax = Math.log(120)
    const targetPpb = Math.exp(logMin + (logMax - logMin) * wave)
    const baseState: ViewportState = {
      ...viewport,
      pixelsPerBeat: 16,
      scrollBeat: 80 + 180 * wave2,
      scrollY: maxScrollY * wave,
    }
    viewport = zoomAtX(baseState, targetPpb, anchorX)
  } else {
    // control-heavy: scroll across a dense view so all 500 clips are processed unoptimized.
    viewport = {
      ...viewport,
      pixelsPerBeat: fitAllPpb * (1 + wave * 3),
      scrollBeat: wave2 * 64,
      scrollY: wave * maxScrollY,
    }
  }

  const playheadBeat = (phase * 128 + runIndex * 19) % totalBeats
  return { viewport, playheadBeat }
}
