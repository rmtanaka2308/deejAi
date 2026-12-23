// The scenes of docs/design/sala.html as data, for the tests and for the scene page (scenes.html).
// The app never imports this file.
import type { QueuedSong, RoomState, Song } from './state'

const mare: Song = { id: 'mare', name: 'Maré', artist: 'Nina Sul', seconds: 240, bpm: 120 }
const lume: Song = { id: 'lume', name: 'Lume', artist: 'Caio Luz', seconds: 252 }
const brisa: Song = { id: 'brisa', name: 'Brisa', artist: 'Lia Vale', seconds: 232 }
const pulso: Song = { id: 'pulso', name: 'Pulso', artist: 'Sol Prado', seconds: 208 }

const queued = (song: Song): QueuedSong =>
  ({ ...song, ready: true, transition: { type: 'crossfade', beats: 16, seconds: 8 } })
const peaks = Array.from({ length: 240 }, (_, i) => (4 + Math.abs(Math.sin(i * 0.14) * 18) + (i * 37 % 23)) / 44)

const playing: RoomState = {
  project: { name: 'Fim de tarde', unsaved: false },
  blocked: {},
  playback: { state: 'playing', song: mare, position: 144, peaks },
  queue: [brisa, lume, pulso].map(queued),
  notices: [],
  suggestionsOn: true,
}

const names = [brisa, lume, pulso, mare]
export function manySongs(count: number, long = false): RoomState {
  return {
    ...playing,
    queue: Array.from({ length: count }, (_, i) => {
      const song = names[i % names.length]
      const words = long ? Array(6).fill('Brisa Lume Pulso Maré').join(' ') : song.name
      const next: QueuedSong = { ...song, id: 'song-' + i, name: words + ' ' + (i + 1), ready: i < 12 }
      if (i < 10) next.transition = i === 1 ? { type: 'fade', beats: 8, seconds: 4 } : { type: 'crossfade', beats: 16, seconds: 8 }
      return next
    }),
  }
}

export const scenes = {
  playing: { title: 'Tocando', state: playing },
  empty: {
    title: 'Vazia',
    state: {
      ...playing, project: { unsaved: false }, playback: undefined, queue: [],
      blocked: { undo: 'Nada para desfazer.', redo: 'Nada para refazer.' },
    },
  },
  preparing: {
    title: 'Preparando',
    state: {
      ...playing, playback: { state: 'stopped', song: mare, position: 0 },
      queue: [queued(brisa), { ...lume, ready: false }, { ...pulso, ready: false }],
    },
  },
  mixing: {
    title: 'Trocando de música',
    state: {
      ...playing,
      playback: {
        state: 'playing', song: mare, position: 230, peaks,
        mix: { to: lume, transition: { type: 'bassSwap', beats: 32, seconds: 16 }, elapsed: 10, total: 16 },
      },
      queue: [brisa, pulso].map(queued),
    },
  },
  error: {
    title: 'Erro ao abrir arquivo',
    state: {
      ...playing,
      notices: [{
        id: 'farol', tone: 'error', actions: ['retry', 'dismiss'],
        text: 'Retiramos Farol.wav da fila porque o arquivo não abriu. Maré continua tocando.',
      }],
    },
  },
  refused: {
    title: 'Ações que não podem acontecer agora',
    state: {
      ...playing,
      project: { name: 'Fim de tarde', unsaved: true },
      blocked: {
        undo: 'Este trecho já tocou. Pause a música para desfazer.',
        redo: 'Nada para refazer.',
        next: 'A troca começa em instantes.',
      },
      queue: [{ ...queued(brisa), blocked: 'A troca para esta música já vai começar.' }, queued(lume), queued(pulso)],
    },
  },
  many: { title: 'Fila com 100 músicas', state: manySongs(100) },
  long: { title: 'Nomes muito longos', state: manySongs(10, true) },
} satisfies Record<string, { title: string, state: RoomState }>
