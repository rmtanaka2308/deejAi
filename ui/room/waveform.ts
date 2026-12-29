import type { SongSpectrum } from '../contract.generated'

/** One sampled vertical bar of a real waveform envelope, in [0, 1]. */
export type WaveformPeaks = Float32Array

/**
 * Collapses the multi-band dB levels of a `SongSpectrum` response into a normalized amplitude envelope
 * `[0, 1]` across `[startSample, endSample)` with `columns` evenly spaced samples.
 * Returns `undefined` when the spectrum has no usable samples for that range.
 */
export function waveformFromSpectrum(
  spectrum: Pick<SongSpectrum, 'state' | 'firstStep' | 'stepsPerSecond' | 'edgesHz' | 'unitDb' | 'levels'>,
  sampleRate: number,
  startSample: number,
  endSample: number,
  columns = 220,
): WaveformPeaks | undefined {
  if (spectrum.state !== 'ready' || !spectrum.levels || !spectrum.edgesHz || spectrum.edgesHz.length < 2) return
  const stepsPerSecond = spectrum.stepsPerSecond ?? 0
  const unitDb = spectrum.unitDb ?? 0
  const firstStep = spectrum.firstStep ?? 0
  if (stepsPerSecond <= 0 || unitDb <= 0 || sampleRate <= 0 || endSample <= startSample || columns <= 0) return

  const bars = spectrum.edgesHz.length - 1
  const binary = atob(spectrum.levels)
  const totalSteps = Math.floor(binary.length / bars)
  if (totalSteps <= 0) return

  const bytes = new Uint8Array(binary.length)
  for (let i = 0; i < binary.length; ++i) bytes[i] = binary.charCodeAt(i)

  // Compute broadband RMS energy (in linear amplitude above the -60 dB spectrum floor) per column.
  const raw = new Float32Array(columns)
  let peak = 0
  let any = false
  for (let col = 0; col < columns; ++col) {
    const s0 = startSample + ((endSample - startSample) * col) / columns
    const s1 = startSample + ((endSample - startSample) * (col + 1)) / columns
    const step0 = Math.max(0, Math.floor((s0 / sampleRate) * stepsPerSecond) - firstStep)
    const rawEnd = Math.ceil((s1 / sampleRate) * stepsPerSecond) - firstStep - 1
    const step1 = Math.min(totalSteps - 1, Math.max(step0, rawEnd))
    if (step1 < 0 || step0 >= totalSteps || step0 > step1) continue

    let colPeak = 0
    for (let step = step0; step <= step1; ++step) {
      let sumPower = 0
      const base = step * bars
      for (let b = 0; b < bars; ++b) {
        const dbAboveFloor = bytes[base + b] * unitDb
        // Convert dB above -60 dB floor back to normalized linear power.
        const db = dbAboveFloor - 60
        sumPower += 10 ** (db / 10)
      }
      const amp = Math.sqrt(sumPower / bars)
      if (amp > colPeak) colPeak = amp
    }
    raw[col] = colPeak
    if (colPeak > peak) peak = colPeak
    if (colPeak > 0) any = true
  }

  if (!any || peak <= 0) return
  const peaks = new Float32Array(columns)
  for (let i = 0; i < columns; ++i) peaks[i] = Math.min(1, raw[i] / peak)
  return peaks
}

/**
 * Turns normalized peaks `[0, 1]` into an SVG path string of vertical strokes centered around `midY`,
 * spanning `[leftX, rightX]` in `viewBox="0 0 1000 100"` coordinates.
 */
export function waveformPath(peaks: WaveformPeaks, leftX: number, rightX: number, midY = 54, maxHalfHeight = 36): string {
  const count = peaks.length
  if (!count || rightX <= leftX) return ''
  const parts: string[] = []
  for (let i = 0; i < count; ++i) {
    const amp = peaks[i]
    if (amp <= 0.01) continue
    const x = leftX + ((rightX - leftX) * (i + 0.5)) / count
    const h = Math.max(1.5, amp * maxHalfHeight)
    parts.push(`M${x.toFixed(1)} ${(midY - h).toFixed(1)}v${(2 * h).toFixed(1)}`)
  }
  return parts.join('')
}

/**
 * Splits a potentially >30s spectrum request into manageable chunks (30 s max) and returns a single merged
 * `SongSpectrum` object covering `[startSample, endSample)` when every chunk is ready.
 * Returns `'pending'` while any chunk is still being measured, or `'none'` if unavailable.
 */
export type LoadedSpectrum =
  | { state: 'ready', peaks: WaveformPeaks }
  | { state: 'pending' }
  | { state: 'none' }

export type SpectrumReader = (
  mediaId: string,
  range: { startSample: number, endSample: number },
) => Promise<SongSpectrum | undefined>

export async function loadWaveformPeaks(
  readSpectrum: SpectrumReader,
  mediaId: string,
  sampleRate: number,
  startSample: number,
  endSample: number,
  columns = 220,
): Promise<LoadedSpectrum> {
  if (!mediaId || sampleRate <= 0 || endSample <= startSample) return { state: 'none' }
  const safeStart = Math.max(0, Math.floor(startSample))
  const safeEnd = Math.ceil(endSample)
  if (safeEnd <= safeStart) return { state: 'none' }
  const response = await readSpectrum(mediaId, { startSample: safeStart, endSample: safeEnd })
  if (!response || response.state === 'none') return { state: 'none' }
  if (response.state === 'pending') return { state: 'pending' }
  const peaks = waveformFromSpectrum(response, sampleRate, safeStart, safeEnd, columns)
  return peaks ? { state: 'ready', peaks } : { state: 'none' }
}
