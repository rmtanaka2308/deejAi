import { describe, expect, it } from 'vitest'
import {
  BENCHMARK_SCENARIOS,
  computeScenarioViewport,
  evaluateScenario,
  summarizeSamples,
} from './timelineBenchmark'

describe('timeline benchmark evaluation', () => {
  it('computes percentiles and summary statistics accurately', () => {
    const stats = summarizeSamples([10, 2, 8, 4, 6])
    expect(stats).toEqual({
      count: 5,
      min: 2,
      mean: 6,
      p50: 6,
      p95: 9.6,
      p99: 9.92,
      max: 10,
    })
  })

  it('avoids failing healthy 60 Hz vsync jitter while still reporting raw < 16.7 ms', () => {
    const frames = Array.from({ length: 100 }, (_, i) => (i % 2 === 0 ? 16.71 : 16.65))
    const draws = Array.from({ length: 100 }, () => 3.2)
    const result = evaluateScenario(frames, draws, 60)
    expect(result.passed).toBe(true)
    expect(result.missedMonitorFrames).toBe(0)
    expect(result.missed60HzFrames).toBe(0)
    expect(result.pctWithinDeadline).toBe(100)
    expect(result.rawPctFrameUnder16_7).toBe(50)
  })

  it('fails slow heavy frames under the exact same criterion on both 60 Hz and 180 Hz', () => {
    const frames = Array.from({ length: 100 }, () => 42.5)
    const draws = Array.from({ length: 100 }, () => 36.1)
    expect(evaluateScenario(frames, draws, 60).passed).toBe(false)
    expect(evaluateScenario(frames, draws, 180).passed).toBe(false)
    expect(evaluateScenario(frames, draws, 180).missedMonitorFrames).toBe(100)
    expect(evaluateScenario(frames, draws, 180).missed60HzFrames).toBe(100)
  })

  it('keeps the exact 16.7 ms deadline on high-refresh monitors', () => {
    const borderline = Array.from({ length: 100 }, () => 19.0)
    const fastDraws = Array.from({ length: 100 }, () => 4.0)
    const eval180 = evaluateScenario(borderline, fastDraws, 180)
    expect(eval180.frameDeadlineMs).toBeCloseTo(16.667, 2)
    expect(eval180.passed).toBe(false)
    expect(eval180.missedMonitorPct).toBe(100)
  })

  it('never passes on monitors too slow to show the goal', () => {
    const frames = Array.from({ length: 100 }, () => 33.3)
    const draws = Array.from({ length: 100 }, () => 1.0)
    const result = evaluateScenario(frames, draws, 30)
    expect(result.passed).toBe(false)
    expect(result.reason).toContain('Inconclusivo')
  })

  it('defines deterministic viewport trajectories for every scenario including control', () => {
    for (const scenario of BENCHMARK_SCENARIOS) {
      const a = computeScenarioViewport(scenario.id, 0.35, 0, 1280, 720, 512, 32)
      const b = computeScenarioViewport(scenario.id, 0.35, 0, 1280, 720, 512, 32)
      expect(a).toEqual(b)
      expect(Number.isFinite(a.viewport.scrollBeat)).toBe(true)
      expect(Number.isFinite(a.viewport.pixelsPerBeat)).toBe(true)
      expect(a.playheadBeat).toBeGreaterThanOrEqual(0)
    }
  })
})
