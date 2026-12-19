import { describe, expect, it } from 'vitest'
import {
  buildWaveformPyramid,
  DEFAULT_CLIP_COUNT,
  DEFAULT_TRACK_COUNT,
  generateTimelineDataset,
  RAW_WAVEFORM_SAMPLES,
  WAVEFORM_BUCKET_SIZES,
} from './timelineData'

const UUID_V4_RE = /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/

describe('timeline dataset generator', () => {
  it('generates 32 tracks and 500 non-overlapping clips with UUID IDs', () => {
    const dataset = generateTimelineDataset()
    expect(dataset.trackCount).toBe(DEFAULT_TRACK_COUNT)
    expect(dataset.clipCount).toBe(DEFAULT_CLIP_COUNT)
    expect(dataset.allClips).toHaveLength(DEFAULT_CLIP_COUNT)

    const seenIds = new Set<string>()
    for (const track of dataset.tracks) {
      expect(track.id).toMatch(UUID_V4_RE)
      expect(seenIds.has(track.id)).toBe(false)
      seenIds.add(track.id)

      let prevEnd = -1
      for (const clip of track.clips) {
        expect(clip.id).toMatch(UUID_V4_RE)
        expect(seenIds.has(clip.id)).toBe(false)
        seenIds.add(clip.id)
        expect(clip.trackId).toBe(track.id)
        expect(clip.startBeat).toBeGreaterThanOrEqual(prevEnd)
        expect(clip.durationBeats).toBeGreaterThan(0)
        expect(clip.waveform.rawSamples).toHaveLength(RAW_WAVEFORM_SAMPLES)
        expect(clip.waveform.levels).toHaveLength(WAVEFORM_BUCKET_SIZES.length)
        prevEnd = clip.startBeat + clip.durationBeats
      }
    }
  })

  it('produces distinct waveforms per clip and valid min/max pyramids', () => {
    const dataset = generateTimelineDataset(4, 8, 64, 120, 42)
    const first = dataset.allClips[0].waveform.rawSamples
    const second = dataset.allClips[1].waveform.rawSamples
    let differences = 0
    for (let i = 0; i < first.length; i++) {
      if (Math.abs(first[i] - second[i]) > 1e-4) differences++
    }
    expect(differences).toBeGreaterThan(100)

    const raw = new Float32Array([-0.8, 0.2, 0.9, -0.1, -0.4, 0.5, 0.1, -0.3])
    const pyramid = buildWaveformPyramid(raw, [4])
    expect(pyramid.levels[0][0]).toBeCloseTo(-0.8, 5)
    expect(pyramid.levels[0][1]).toBeCloseTo(0.9, 5)
    expect(pyramid.levels[0][2]).toBeCloseTo(-0.4, 5)
    expect(pyramid.levels[0][3]).toBeCloseTo(0.5, 5)
  })
})
