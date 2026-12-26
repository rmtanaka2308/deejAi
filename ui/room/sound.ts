import type { createClient } from '../commands'
import type { RoomPlayback, RoomSound, RoomSoundPoint } from '../contract.generated'
import { createSpectrum, fileSample } from '../spectrum'

type Client = Pick<ReturnType<typeof createClient>, 'readSpectrum'>
type Reader = { mediaId: string, sampleRate: number, spectrum: ReturnType<typeof createSpectrum> }

const silenceDb = -120

/** Linear interpolation of a curve of `[sample, dB]` points, holding the first and last values outside the range. */
export function curveAt(points: readonly RoomSoundPoint[], sample: number): number {
  const last = points.length - 1
  if (last <= 0 || sample <= points[0][0]) return points[0][1]
  if (sample >= points[last][0]) return points[last][1]
  let low = 0, high = last
  while (low + 1 < high) {
    const mid = (low + high) >> 1
    if (points[mid][0] <= sample) low = mid
    else high = mid
  }
  const [s0, v0] = points[low], [s1, v1] = points[high]
  return s1 === s0 ? v1 : v0 + (v1 - v0) * ((sample - s0) / (s1 - s0))
}

/**
 * Applies the heard volume and optional 8th-order Butterworth bass shelf (`|H|^2 = (g^2 + w^16) / (1 + w^16)`)
 * to raw per-band levels in dB above silence.
 */
function applySound(
  raw: Float32Array, edgesHz: readonly number[] | undefined, sound: RoomSound, sample: number,
): Float32Array {
  const out = new Float32Array(raw.length)
  const volumeDb = curveAt(sound.volume, sample)
  if (volumeDb <= silenceDb) return out
  const bassDb = sound.bass ? curveAt(sound.bass.points, sample) : 0
  const hasBass = !!sound.bass && bassDb !== 0 && !!edgesHz && edgesHz.length > raw.length
  const g2 = hasBass ? 10 ** (bassDb / 10) : 1
  const belowHz = sound.bass?.belowHz ?? 1
  for (let i = 0; i < raw.length; ++i) {
    let db = raw[i] + volumeDb
    if (hasBass) {
      // Geometric center of the band matches the log-spaced frequency bands.
      const w = Math.sqrt(edgesHz[i] * edgesHz[i + 1]) / belowHz
      if (w < 100) {
        const w16 = w ** 16
        const gain2 = (g2 + w16) / (1 + w16)
        db += gain2 > 0 ? 10 * Math.log10(gain2) : silenceDb
      }
    }
    out[i] = db > 0 ? db : 0
  }
  return out
}

/**
 * Keeps one spectrum reader per active song in the Sala (`songId`), releasing each reader as soon as the song leaves
 * the scene so memory stays bounded in long sessions and duplicate media entries never mix positions.
 */
export function createRoomLevels(client: Client) {
  const readers = new Map<string, Reader>()

  function soundFor(playback: RoomPlayback, songId: string): RoomSound | undefined {
    if (songId === playback.song.id) return playback.sound
    if (playback.mix && songId === playback.mix.to.id) return playback.mix.sound
  }

  return {
    /** Drops readers for songs that left the scene or whose media/sample rate changed. */
    sync(playback: RoomPlayback | undefined, sampleRate: number) {
      if (!playback || !sampleRate) {
        readers.clear()
        return
      }
      for (const [songId, reader] of readers) {
        const sound = soundFor(playback, songId)
        if (!sound || reader.mediaId !== sound.mediaId || reader.sampleRate !== sampleRate) readers.delete(songId)
      }
    },

    /** Levels in dB above silence for `songId` at the current project `sample`, or nothing before `startSample` or while loading. */
    levels(
      playback: RoomPlayback | undefined, sample: number | undefined, sampleRate: number, songId: string,
    ): Float32Array | undefined {
      if (!playback || sample === undefined || !sampleRate) return
      const sound = soundFor(playback, songId)
      if (!sound || sample < sound.startSample) return
      let reader = readers.get(songId)
      if (!reader || reader.mediaId !== sound.mediaId || reader.sampleRate !== sampleRate) {
        reader = { mediaId: sound.mediaId, sampleRate, spectrum: createSpectrum(client, sound.mediaId, sampleRate) }
        readers.set(songId, reader)
      }
      const raw = reader.spectrum.at(fileSample(sound, sample))
      return raw && applySound(raw, reader.spectrum.edgesHz(), sound, sample)
    },

    clear() {
      readers.clear()
    },
  }
}
