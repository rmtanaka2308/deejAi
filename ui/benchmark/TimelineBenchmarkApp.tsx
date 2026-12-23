import { useEffect, useRef } from 'react'
import { getNativeFunction } from '@juce-framework/webview'
import {
  AudioLoadStats,
  BENCHMARK_SCENARIOS,
  computeScenarioViewport,
  evaluateScenario,
  RunResult,
  ScenarioResult,
  summarizeSamples,
  WindowStateSnapshot,
} from './timelineBenchmark'
import { generateTimelineDataset } from './timelineData'
import { renderTimelineFrame } from '../timeline/timelineRenderer'

export interface BenchmarkConfig {
  enabled: boolean
  runs: number
  sizeMode: string
  label: string
  outputPath: string
  systemInfo: {
    os: string
    buildConfig: string
    cpu: string
    logicalCores: number
    gpu: string
    webView2RuntimeVersion: string
    display: {
      physicalWidth: number
      physicalHeight: number
      refreshRateHz: number
      scale: number
      windowDpi: number
      windowScale: number
    }
  }
}

interface NativeBenchmarkApi {
  getWindowState: () => Promise<WindowStateSnapshot>
  startAudioLoad: () => Promise<boolean>
  stopAudioLoad: () => Promise<AudioLoadStats | null>
  finishBenchmark: (payloadJson: string, passed: boolean) => Promise<boolean>
}

function getNativeApi(): NativeBenchmarkApi {
  const getWindowStateFn = getNativeFunction('getWindowState')
  const setAudioLoadFn = getNativeFunction('setAudioLoadEnabled')
  const finishFn = getNativeFunction('finishBenchmark')
  return {
    getWindowState: async () => (await getWindowStateFn()) as WindowStateSnapshot,
    startAudioLoad: async () => Boolean(await setAudioLoadFn(true)),
    stopAudioLoad: async () => (await setAudioLoadFn(false)) as AudioLoadStats | null,
    finishBenchmark: async (payloadJson: string, passed: boolean) => Boolean(await finishFn(payloadJson, passed)),
  }
}

function waitFrames(count: number, drawFrame: (now: number) => void, signal: { cancelled: boolean }): Promise<void> {
  return new Promise(resolve => {
    let remaining = count
    const step = (now: number) => {
      if (signal.cancelled) {
        resolve()
        return
      }
      drawFrame(now)
      remaining--
      if (remaining <= 0) resolve()
      else requestAnimationFrame(step)
    }
    requestAnimationFrame(step)
  })
}

export function TimelineBenchmarkApp({ config }: { config: BenchmarkConfig }) {
  const canvasRef = useRef<HTMLCanvasElement | null>(null)

  useEffect(() => {
    document.body.classList.add('benchmark-mode')
    const canvas = canvasRef.current
    if (!canvas) return
    const ctx = canvas.getContext('2d', { alpha: false })
    if (!ctx) return

    const signal = { cancelled: false }
    const dataset = generateTimelineDataset()
    const api = getNativeApi()
    let viewW = Math.max(320, window.innerWidth)
    let viewH = Math.max(240, window.innerHeight)
    let dpr = window.devicePixelRatio || 1

    const syncCanvasSize = () => {
      viewW = Math.max(320, window.innerWidth)
      viewH = Math.max(240, window.innerHeight)
      dpr = window.devicePixelRatio || 1
      const pixelW = Math.round(viewW * dpr)
      const pixelH = Math.round(viewH * dpr)
      if (canvas.width !== pixelW || canvas.height !== pixelH) {
        canvas.width = pixelW
        canvas.height = pixelH
      }
    }

    const onResize = () => syncCanvasSize()
    window.addEventListener('resize', onResize)
    syncCanvasSize()

    const run = async () => {
      const benchStartWallIso = new Date().toISOString()
      const benchStartPerf = performance.now()
      const runsPerScenario = Math.max(1, config.runs || 5)
      const monitorHz = config.systemInfo.display.refreshRateHz || 60

      // Let initial layout, WebView2 swapchain, and window foreground focus settle.
      await waitFrames(12, () => {
        syncCanvasSize()
        const { viewport, playheadBeat } = computeScenarioViewport(
          'scroll',
          0,
          0,
          viewW,
          viewH,
          dataset.totalBeats,
          dataset.trackCount,
        )
        renderTimelineFrame(ctx, dataset, viewport, dpr, {
          playheadBeat,
          statusLabel: 'Aquecendo…',
        })
      }, signal)

      const initialWindowState = await api.getWindowState()

      // Global discarded warmup before measuring any scenario.
      await new Promise<void>(resolve => {
        const warmupStart = performance.now()
        const tick = (now: number) => {
          if (signal.cancelled) {
            resolve()
            return
          }
          syncCanvasSize()
          const elapsed = now - warmupStart
          const { viewport, playheadBeat } = computeScenarioViewport(
            elapsed < 300 ? 'scroll' : 'zoom-cursor',
            (elapsed % 600) / 600,
            0,
            viewW,
            viewH,
            dataset.totalBeats,
            dataset.trackCount,
          )
          renderTimelineFrame(ctx, dataset, viewport, dpr, {
            playheadBeat,
            statusLabel: 'Aquecendo…',
          })
          if (elapsed >= 600) resolve()
          else requestAnimationFrame(tick)
        }
        requestAnimationFrame(tick)
      })

      const scenarioResults: ScenarioResult[] = []

      for (const scenario of BENCHMARK_SCENARIOS) {
        if (signal.cancelled) return
        if (scenario.usesAudioLoad && !(await api.startAudioLoad())) {
          throw new Error('A carga de áudio simulada não iniciou.')
        }

        const runs: RunResult[] = []
        const allFrameIntervals: number[] = []
        const allDrawCosts: number[] = []

        for (let r = 0; r < runsPerScenario; r++) {
          if (signal.cancelled) break

          // Per-run warmup (discarded) to avoid scenario-transition spikes.
          await new Promise<void>(resolve => {
            const warmStart = performance.now()
            let warmFrames = 0
            const step = (now: number) => {
              if (signal.cancelled) {
                resolve()
                return
              }
              syncCanvasSize()
              const progress = Math.min(1, (now - warmStart) / Math.max(1, scenario.warmupMs))
              const { viewport, playheadBeat } = computeScenarioViewport(
                scenario.id,
                progress * 0.1,
                r,
                viewW,
                viewH,
                dataset.totalBeats,
                dataset.trackCount,
              )
              renderTimelineFrame(ctx, dataset, viewport, dpr, {
                playheadBeat,
                heavyControl: scenario.heavyControl,
                statusLabel: `${scenario.id} · aquecimento`,
              })
              warmFrames++
              if (now - warmStart >= scenario.warmupMs && warmFrames >= 4) resolve()
              else requestAnimationFrame(step)
            }
            requestAnimationFrame(step)
          })

          const windowStateStart = await api.getWindowState()
          const visibilityStateStart = document.visibilityState
          const hasFocusStart = document.hasFocus()

          const frameIntervalsMs: number[] = []
          const drawCostsMs: number[] = []
          let visibleClipsSum = 0
          let drawnClipsSum = 0
          let waveformPointsSum = 0
          let renderedFrames = 0
          let runStartPerf = 0
          let lastTimestamp: number | null = null

          await new Promise<void>(resolve => {
            const tick = (timestamp: number) => {
              if (signal.cancelled) {
                resolve()
                return
              }
              syncCanvasSize()
              if (runStartPerf === 0) runStartPerf = timestamp
              const elapsed = timestamp - runStartPerf
              const progress = Math.min(1, elapsed / Math.max(1, scenario.durationMs))
              const { viewport, playheadBeat } = computeScenarioViewport(
                scenario.id,
                progress,
                r,
                viewW,
                viewH,
                dataset.totalBeats,
                dataset.trackCount,
              )

              const drawStart = performance.now()
              const metrics = renderTimelineFrame(ctx, dataset, viewport, dpr, {
                playheadBeat,
                heavyControl: scenario.heavyControl,
                statusLabel: `${scenario.id} · ${r + 1}/${runsPerScenario}`,
              })
              const drawEnd = performance.now()

              if (lastTimestamp !== null) {
                frameIntervalsMs.push(Math.round((timestamp - lastTimestamp) * 1000) / 1000)
                drawCostsMs.push(Math.round((drawEnd - drawStart) * 1000) / 1000)
                visibleClipsSum += metrics.visibleClips
                drawnClipsSum += metrics.drawnClips
                waveformPointsSum += metrics.waveformPoints
                renderedFrames++
              }
              lastTimestamp = timestamp

              const hitNormalEnd = elapsed >= scenario.durationMs && renderedFrames >= scenario.minFrames
              const hitHardCap = elapsed >= scenario.maxDurationMs
              if (hitNormalEnd || hitHardCap) resolve()
              else requestAnimationFrame(tick)
            }
            requestAnimationFrame(tick)
          })

          const runDurationMs = Math.round((performance.now() - runStartPerf) * 100) / 100
          const windowStateEnd = await api.getWindowState()
          const visibilityStateEnd = document.visibilityState
          const hasFocusEnd = document.hasFocus()
          const valid =
            visibilityStateStart === 'visible' &&
            visibilityStateEnd === 'visible' &&
            windowStateStart.visible &&
            windowStateEnd.visible &&
            !windowStateStart.minimized &&
            !windowStateEnd.minimized &&
            windowStateStart.foreground &&
            windowStateEnd.foreground

          for (let i = 0; i < frameIntervalsMs.length; i++) allFrameIntervals.push(frameIntervalsMs[i])
          for (let i = 0; i < drawCostsMs.length; i++) allDrawCosts.push(drawCostsMs[i])

          runs.push({
            runIndex: r + 1,
            durationMs: runDurationMs,
            frameIntervalsMs,
            drawCostsMs,
            frameStats: summarizeSamples(frameIntervalsMs),
            drawStats: summarizeSamples(drawCostsMs),
            evaluation: evaluateScenario(frameIntervalsMs, drawCostsMs, monitorHz),
            avgVisibleClips: renderedFrames > 0 ? Math.round((visibleClipsSum / renderedFrames) * 10) / 10 : 0,
            avgDrawnClips: renderedFrames > 0 ? Math.round((drawnClipsSum / renderedFrames) * 10) / 10 : 0,
            avgWaveformPoints: renderedFrames > 0 ? Math.round(waveformPointsSum / renderedFrames) : 0,
            visibilityStateStart,
            visibilityStateEnd,
            hasFocusStart,
            hasFocusEnd,
            windowStateStart,
            windowStateEnd,
            valid,
          })
        }

        let audioLoadStats: AudioLoadStats | undefined
        if (scenario.usesAudioLoad) {
          const stats = await api.stopAudioLoad()
          if (!stats || stats.blocksProcessed === 0) throw new Error('A carga de áudio simulada não processou blocos.')
          audioLoadStats = stats
        }

        scenarioResults.push({
          id: scenario.id,
          label: scenario.label,
          description: scenario.description,
          expectPass: scenario.expectPass,
          heavyControl: scenario.heavyControl,
          usesAudioLoad: scenario.usesAudioLoad,
          runs,
          aggregateFrameStats: summarizeSamples(allFrameIntervals),
          aggregateDrawStats: summarizeSamples(allDrawCosts),
          aggregateEvaluation: evaluateScenario(allFrameIntervals, allDrawCosts, monitorHz),
          audioLoadStats,
          allRunsValid: runs.every(runItem => runItem.valid),
        })
      }

      const finalWindowState = await api.getWindowState()
      const totalDurationMs = Math.round((performance.now() - benchStartPerf) * 100) / 100
      const mainScenarios = scenarioResults.filter(s => s.expectPass)
      const controlScenarios = scenarioResults.filter(s => !s.expectPass)
      const mainPassed = mainScenarios.every(s => s.aggregateEvaluation.passed)
      const controlRejected = controlScenarios.every(s => !s.aggregateEvaluation.passed)
      const allValid = scenarioResults.every(s => s.allRunsValid)

      const report = {
        schemaVersion: 1,
        benchmark: 'f0-3-timeline-webview',
        startedAt: benchStartWallIso,
        finishedAt: new Date().toISOString(),
        totalDurationMs,
        label: config.label,
        sizeMode: config.sizeMode,
        runsPerScenario,
        dataset: {
          trackCount: dataset.trackCount,
          clipCount: dataset.clipCount,
          totalBeats: dataset.totalBeats,
          bpm: dataset.bpm,
          generationTimeMs: Math.round(dataset.generationTimeMs * 100) / 100,
        },
        environment: {
          ...config.systemInfo,
          userAgent: navigator.userAgent,
          innerWidth: window.innerWidth,
          innerHeight: window.innerHeight,
          outerWidth: window.outerWidth,
          outerHeight: window.outerHeight,
          devicePixelRatio: window.devicePixelRatio || 1,
          initialWindowState,
          finalWindowState,
        },
        criterion: {
          originalGoal: 'Pelo menos 95% dos quadros abaixo de 16,7 ms durante zoom e rolagem.',
          passThresholdPct: 95,
          frameDeadlineFormula:
            'Em monitor próximo de 60 Hz (intervalo de 15 a 17,5 ms), prazo = 1,5 × intervalo do monitor para evitar reprovação falsa por arredondamento de vsync. Em monitor mais rápido, prazo = 16,6667 ms. Em monitor mais lento, o resultado é inconclusivo e não passa. Além disso, >= 95% dos custos de desenho na CPU devem ser < 16,7 ms.',
          missedMonitorFrameDefinition: 'frameIntervalMs > 1,5 × (1000 / refreshRateHz)',
          missed60HzFrameDefinition: 'frameIntervalMs > 25,0 ms',
        },
        summary: {
          mainScenariosPassed: mainPassed,
          controlScenarioRejected: controlRejected,
          allRunsValid: allValid,
          overallPassed: mainPassed && controlRejected && allValid,
        },
        scenarios: scenarioResults,
      }

      await api.finishBenchmark(JSON.stringify(report, null, 2), report.summary.overallPassed)
    }

    void run().catch(async error => {
      const message = error instanceof Error ? error.message : String(error)
      await api.finishBenchmark(JSON.stringify({ schemaVersion: 1, error: message }, null, 2), false)
    })

    return () => {
      signal.cancelled = true
      window.removeEventListener('resize', onResize)
      document.body.classList.remove('benchmark-mode')
    }
  }, [config])

  return <canvas ref={canvasRef} className="timeline-canvas" aria-label="Linha do tempo do teste de desempenho" />
}
