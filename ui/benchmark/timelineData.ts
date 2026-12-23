export const DEFAULT_TRACK_COUNT = 32
export const DEFAULT_CLIP_COUNT = 500
export const DEFAULT_TOTAL_BEATS = 512 // 128 bars in 4/4
export const DEFAULT_BPM = 120
export const RAW_WAVEFORM_SAMPLES = 4096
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

export interface TimelineDataset {
  totalBeats: number
  bpm: number
  tracks: TimelineTrack[]
  allClips: TimelineClip[]
  clipCount: number
  trackCount: number
  generationTimeMs: number
}

const TRACK_COLORS = ['#81cfff', '#64dfbe', '#c5aaff', '#ffb77f'] as const

const TRACK_ROLE_NAMES = [
  'Bumbo',
  'Caixa',
  'Chimbal',
  'Percussão',
  'Baixo',
  'Baixo sintético',
  'Guitarra base',
  'Guitarra solo',
  'Teclado',
  'Piano',
  'Pad',
  'Cordas',
  'Metais',
  'Voz principal',
  'Voz dobra',
  'Coro',
] as const

function createRng(seed: number): () => number {
  let state = seed >>> 0
  return () => {
    state = (state + 0x6d2b79f5) >>> 0
    let t = Math.imul(state ^ (state >>> 15), 1 | state)
    t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296
  }
}

function deterministicUuid(rng: () => number): string {
  const hex = '0123456789abcdef'
  const bytes = new Uint8Array(16)
  for (let i = 0; i < 16; i++) {
    bytes[i] = Math.floor(rng() * 256)
  }
  // Set RFC 4122 version 4 and variant bits.
  bytes[6] = (bytes[6] & 0x0f) | 0x40
  bytes[8] = (bytes[8] & 0x3f) | 0x80
  let out = ''
  for (let i = 0; i < 16; i++) {
    out += hex[bytes[i] >> 4] + hex[bytes[i] & 0x0f]
    if (i === 3 || i === 5 || i === 7 || i === 9) out += '-'
  }
  return out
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

function generateClipWaveform(rng: () => number, styleIndex: number, sampleCount: number): Float32Array {
  const samples = new Float32Array(sampleCount)
  const baseFreq = 6 + rng() * 22
  const harmonic = 1.5 + rng() * 4.5
  const pulseCount = styleIndex % 4 === 0 ? 8 + Math.floor(rng() * 16) : 3 + Math.floor(rng() * 6)
  const phaseA = rng() * Math.PI * 2
  const phaseB = rng() * Math.PI * 2
  const sharpness = styleIndex % 4 === 0 ? 4.5 : 1.4
  const modDepth = 0.25 + rng() * 0.55

  for (let i = 0; i < sampleCount; i++) {
    const t = i / sampleCount
    const pulsePos = (t * pulseCount) % 1
    const transient = Math.exp(-pulsePos * sharpness * 2.2)
    const envelope = Math.min(1, t * 20) * Math.min(1, (1 - t) * 20)
    const toneA = Math.sin(t * Math.PI * 2 * baseFreq + phaseA)
    const toneB = Math.sin(t * Math.PI * 2 * baseFreq * harmonic + phaseB) * 0.45
    const texture = (rng() * 2 - 1) * (styleIndex % 4 === 0 ? 0.35 : 0.14)
    const shaped = (toneA + toneB + texture) * (1 - modDepth + modDepth * transient) * envelope
    samples[i] = Math.max(-1, Math.min(1, shaped * 0.72))
  }
  return samples
}

export function generateTimelineDataset(
  trackCount = DEFAULT_TRACK_COUNT,
  clipCount = DEFAULT_CLIP_COUNT,
  totalBeats = DEFAULT_TOTAL_BEATS,
  bpm = DEFAULT_BPM,
  seed = 0x5f3759df,
): TimelineDataset {
  const startTime = typeof performance !== 'undefined' ? performance.now() : Date.now()
  const rng = createRng(seed)
  const tracks: TimelineTrack[] = []
  const allClips: TimelineClip[] = []

  const basePerTrack = Math.floor(clipCount / trackCount)
  const remainder = clipCount % trackCount

  for (let t = 0; t < trackCount; t++) {
    const role = TRACK_ROLE_NAMES[t % TRACK_ROLE_NAMES.length]
    const group = Math.floor(t / TRACK_ROLE_NAMES.length) + 1
    const trackId = deterministicUuid(rng)
    const color = TRACK_COLORS[t % TRACK_COLORS.length]
    const trackClipCount = basePerTrack + (t < remainder ? 1 : 0)
    const clips: TimelineClip[] = []

    // Partition the timeline evenly across this track's clips to guarantee zero overlaps.
    const slotWidth = totalBeats / Math.max(1, trackClipCount)
    for (let c = 0; c < trackClipCount; c++) {
      const slotStart = c * slotWidth
      const maxDuration = Math.max(1.5, slotWidth * 0.92)
      const minDuration = Math.max(1, slotWidth * 0.38)
      const durationBeats = Math.round((minDuration + rng() * (maxDuration - minDuration)) * 4) / 4
      const maxOffset = Math.max(0, slotWidth - durationBeats)
      const startBeat = Math.round((slotStart + rng() * maxOffset) * 4) / 4
      const rawSamples = generateClipWaveform(rng, t, RAW_WAVEFORM_SAMPLES)
      const clip: TimelineClip = {
        id: deterministicUuid(rng),
        trackId,
        name: `${role} ${String(c + 1).padStart(2, '0')}`,
        startBeat,
        durationBeats,
        fadeInBeats: Math.min(durationBeats * 0.15, rng() > 0.65 ? 0.5 + rng() * 1.5 : 0),
        fadeOutBeats: Math.min(durationBeats * 0.15, rng() > 0.65 ? 0.5 + rng() * 1.5 : 0),
        muted: rng() < 0.04,
        selected: t === 1 && c === 1,
        color,
        waveform: buildWaveformPyramid(rawSamples),
      }
      clips.push(clip)
      allClips.push(clip)
    }

    tracks.push({
      id: trackId,
      name: `${role} ${group}`,
      color,
      muted: t === 19,
      solo: false,
      clips,
    })
  }

  const endTime = typeof performance !== 'undefined' ? performance.now() : Date.now()
  return {
    totalBeats,
    bpm,
    tracks,
    allClips,
    clipCount: allClips.length,
    trackCount: tracks.length,
    generationTimeMs: endTime - startTime,
  }
}
