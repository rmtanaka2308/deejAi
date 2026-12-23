export const WAVEFORM_BUCKET_SIZES = [4, 16, 64, 256] as const

export interface WaveformPyramid {
  rawSamples: Float32Array
  /** Interleaved [min, max] pairs for each bucket size in WAVEFORM_BUCKET_SIZES. */
  levels: Float32Array[]
  bucketSizes: readonly number[]
}

export interface TimelineTrack {
  id: string
  name: string
  color: string
  muted: boolean
  solo: boolean
  clips: TimelineClip[]
}

export interface TimelineClip {
  id: string
  trackId: string
  name: string
  startBeat: number
  durationBeats: number
  fadeInBeats: number
  fadeOutBeats: number
  muted: boolean
  selected: boolean
  color: string
  waveform: WaveformPyramid
}

/** What the renderer draws. */
export interface TimelineModel {
  totalBeats: number
  bpm: number
  tracks: TimelineTrack[]
  clipCount: number
  trackCount: number
}

export function buildWaveformPyramid(
  rawSamples: Float32Array,
  bucketSizes: readonly number[] = WAVEFORM_BUCKET_SIZES,
): WaveformPyramid {
  const levels = bucketSizes.map(bucketSize => {
    const bucketCount = Math.ceil(rawSamples.length / bucketSize)
    const pairs = new Float32Array(bucketCount * 2)
    for (let b = 0; b < bucketCount; b++) {
      const start = b * bucketSize
      const end = Math.min(rawSamples.length, start + bucketSize)
      let min = Infinity
      let max = -Infinity
      for (let i = start; i < end; i++) {
        const s = rawSamples[i]
        if (s < min) min = s
        if (s > max) max = s
      }
      pairs[b * 2] = min === Infinity ? 0 : min
      pairs[b * 2 + 1] = max === -Infinity ? 0 : max
    }
    return pairs
  })
  return { rawSamples, levels, bucketSizes }
}
