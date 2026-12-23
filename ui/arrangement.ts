import type { Clip, Command, ProjectSnapshot } from './contract.generated'

export type Slot = 'first' | 'second'
export const slots = ['first', 'second'] as const
export const names = { first: 'Primeira música', second: 'Segunda música' }

// These two reserved names survive undo and reload even if the second track was added first.
export const track = (p: ProjectSnapshot, slot: Slot) => p.tracks.find(t => t.name === names[slot])

// How long a clip is heard, in samples. Rounds the edges, like heardRange() in core/ClipTime.h.
export function heardSamples(clip: Clip) {
  const heard = (sample: number) => Math.round(sample / (clip.stretch?.speed ?? 1))
  const start = heard(clip.sourceOffsetSamples)
  return Math.max(1, heard(clip.sourceOffsetSamples + clip.lengthSamples) - start)
}

export function timing(p: ProjectSnapshot) {
  const last = track(p, 'second')?.clips[0]
  const samples = (beats: number) => Math.round(beats * 60 * p.sampleRate / p.tempo.bpm)
  const start = samples(last?.startBeat ?? 0)
  const fade = { start, end: start + samples(last?.fadeInBeats ?? 0) }
  return { fade, preview: Math.max(0, start - 3 * p.sampleRate), end: last ? start + heardSamples(last) : 0 }
}

export function arrange(p: ProjectSnapshot, slot: Slot, mediaId: string, newId: () => string): Command[] {
  const song = p.media.find(m => m.id === mediaId)!
  const target = track(p, slot)
  const otherTrack = track(p, slot === 'first' ? 'second' : 'first')
  const other = otherTrack?.clips[0]
  const otherSamples = other ? heardSamples(other) : 0
  const commands: Command[] = []
  const trackId = target?.id ?? newId()
  if (!target) commands.push({ kind: 'add_track', id: trackId, name: names[slot] })
  if (target?.clips.length) commands.push({ kind: 'delete_clip', clipId: target.clips[0].id })

  const beats = (samples: number) => samples * p.tempo.bpm / (60 * p.sampleRate)
  const overlap = Math.min(8 * p.sampleRate, Math.floor(Math.min(song.durationSamples, otherSamples) / 2))
  const fade = beats(overlap)
  const first = slot === 'first'
  const start = beats((first ? song.durationSamples : otherSamples) - overlap)
  commands.push({ kind: 'create_clip', id: newId(), trackId, mediaId, sourceOffsetSamples: 0,
    startBeat: first ? 0 : start, lengthSamples: song.durationSamples,
    fadeInBeats: first ? 0 : fade, fadeOutBeats: first ? fade : 0 })
  if (other && otherTrack) {
    if (first) commands.push({ kind: 'move_clip', clipId: other.id, targetTrackId: otherTrack.id, startBeat: start })
    commands.push({ kind: 'set_clip_fades', clipId: other.id, fadeInBeats: first ? fade : 0, fadeOutBeats: first ? 0 : fade })
  }
  return commands
}
