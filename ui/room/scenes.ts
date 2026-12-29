// The scenes of docs/design/sala.html as data, for the tests and for the scene page (scenes.html).
// The app never imports this file.
import { volumeAt } from './rules'
import type { QueuedSong, RoomState, Song, Transition, TransitionChoice, TransitionType } from './state'

const mare: Song = { id: 'mare', name: 'Maré', artist: 'Nina Sul', seconds: 240, bpm: 120 }
const lume: Song = { id: 'lume', name: 'Lume', artist: 'Caio Luz', seconds: 252 }
const brisa: Song = { id: 'brisa', name: 'Brisa', artist: 'Lia Vale', seconds: 232 }
const pulso: Song = { id: 'pulso', name: 'Pulso', artist: 'Sol Prado', seconds: 208 }

const cais: Song = { id: 'cais', name: 'Cais', artist: 'Rui Mar', seconds: 200 }
const vento: Song = { id: 'vento', name: 'Vento', artist: 'Ana Serra', seconds: 226 }
const farol: Song = { id: 'farol', name: 'Farol', artist: 'Trio Norte', seconds: 245 }

const queued = (song: Song): QueuedSong =>
  ({ ...song, ready: true, transition: { type: 'crossfade', beats: 16, seconds: 8 } })

const playing: RoomState = {
  project: { name: 'Fim de tarde', unsaved: false },
  blocked: {},
  playback: { state: 'playing', song: mare, position: 144 },
  queue: [brisa, lume, pulso].map(queued),
  notices: [],
  suggestionsOn: true,
  automaticOrder: true,
  suggestion: {
    id: 'next', song: lume, reason: 'Mesma velocidade e tons que combinam.',
    transition: { type: 'bassSwap', beats: 32, seconds: 16 },
  },
}
const calm: RoomState = { ...playing, suggestion: undefined }
const separating = {
  ...calm, mashup: { kind: 'making', voice: 'Maré', base: 'Lume', step: 'separating', progress: 0.42 },
} satisfies RoomState

const blocks = [8, 16, 32].map(beats => ({ beats, seconds: beats / 2 }))
export const choices: Record<TransitionType, TransitionChoice> = {
  crossfade: { durations: blocks, usual: 16, reason: 'Maré só tem mais 16 segundos para dividir com Brisa.' },
  bassSwap: { durations: blocks, usual: 16 },
  fade: {
    durations: [{ beats: 2, seconds: 2 }, { beats: 4, seconds: 3 }, { beats: 8, seconds: 6 }], usual: 4,
    reason: 'Uma subida mais longa deixaria o som baixo por tempo demais.',
  },
  cut: { durations: [] },
}
const editing = {
  ...calm,
  editor: {
    songId: 'brisa', from: 'Maré', transition: { type: 'crossfade', beats: 16, seconds: 8 }, choices,
    orderWaits: true, suggestion: {
      id: 'transition', transition: { type: 'bassSwap', beats: 32, seconds: 16 },
      reason: 'Os ritmos combinam. Só os sons mais baixos mudam de uma vez.',
    },
  },
} satisfies RoomState

const rising: Transition = { type: 'fade', beats: 4, seconds: 3 }
const editingFade = {
  ...editing, queue: [{ ...queued(brisa), transition: rising }, queued(lume), queued(pulso)],
  editor: { ...editing.editor, transition: rising, suggestion: undefined, orderWaits: false },
} satisfies RoomState
const apart: TransitionChoice = { durations: [], blocked: 'As velocidades são distantes, e as batidas brigariam.' }

/** Only what the engine sends in the first version (PR 2b of ADR 0010). */
const first = ({ blocked, playback, queue, notices }: RoomState): RoomState => ({
  blocked, notices,
  playback,
  queue: queue.map(({ transition: _, ...song }) => song),
})
const nothing = first({ ...calm, playback: undefined, queue: [] })

const names = [brisa, lume, pulso, mare]
export function manySongs(count: number, long = false): RoomState {
  return {
    ...calm,
    queue: Array.from({ length: count }, (_, i) => {
      const song = names[i % names.length]
      const words = long ? Array(6).fill('Brisa Lume Pulso Maré').join(' ') : song.name
      const next: QueuedSong = { ...song, id: 'song-' + i, name: words + ' ' + (i + 1), ready: i < 12 }
      if (i < 10) next.transition = i === 1 ? rising : { type: 'crossfade', beats: 16, seconds: 8 }
      return next
    }),
  }
}

/** A day before today and a time on the clock of the person, as the engine writes it. */
function daysAgo(days: number, hour: number, minute: number) {
  const now = new Date()
  return new Date(now.getFullYear(), now.getMonth(), now.getDate() - days, hour, minute).toISOString()
}

export const scenes = {
  playing: { title: 'Tocando com sugestão', state: playing },
  empty: {
    title: 'Vazia',
    state: {
      ...calm, project: { unsaved: false }, playback: undefined, queue: [],
      blocked: { undo: 'Nada para desfazer.', redo: 'Nada para refazer.' },
    },
  },
  preparing: {
    title: 'Preparando',
    state: {
      ...calm, playback: { state: 'stopped', song: mare, position: 0 },
      queue: [queued(brisa), { ...lume, ready: false, reading: { progress: 0.4 } }, { ...pulso, ready: false }],
    },
  },
  measuring: {
    title: 'Preparando um arquivo que não diz a duração',
    state: {
      ...calm,
      queue: [queued(brisa), { ...lume, seconds: undefined, ready: false, reading: {} }, { ...pulso, ready: false }],
    },
  },
  mixing: {
    title: 'Trocando de música',
    state: {
      ...calm,
      playback: {
        state: 'playing', song: mare, position: 230,
        // It ends a little before 16 s, when the song that leaves can no longer be heard.
        mix: { to: lume, transition: { type: 'bassSwap', beats: 32, seconds: 16 }, elapsed: 10, total: 15.5 },
      },
      queue: [brisa, pulso].map(queued),
    },
  },
  error: {
    title: 'Erro ao abrir arquivo',
    state: {
      ...calm,
      notices: [{
        id: 'farol', tone: 'error', actions: ['retry', 'dismiss'],
        text: 'Retiramos Farol.wav da fila porque o arquivo não abriu. Maré continua tocando.',
      }],
    },
  },
  accepted: {
    title: 'Sugestão aceita',
    state: {
      ...calm,
      queue: [
        { ...queued(lume), fixed: true, transition: { type: 'bassSwap', beats: 32, seconds: 16 } },
        queued(brisa), queued(pulso),
      ],
      notices: [{
        id: 'accepted', tone: 'success', actions: ['undo'],
        text: 'Lume ficou em primeiro. Troca de graves por 16 segundos.',
      }],
    },
  },
  dismissed: {
    title: 'Sugestão dispensada',
    state: {
      ...calm,
      notices: [{ id: 'dismissed', tone: 'info', text: 'Sugestão dispensada. Brisa continua em primeiro.' }],
    },
  },
  mashup: {
    title: 'Mashup · escolha',
    state: {
      ...calm, played: [cais],
      mashup: { kind: 'choosing', pairs: [
        { voiceId: 'mare', baseId: 'lume', reason: 'Mesmo ritmo e tom.' },
        { voiceId: 'brisa', baseId: 'pulso', reason: 'O tom combina se a voz subir um pouco.' },
        { voiceId: 'lume', baseId: 'mare', reason: 'Mesmo ritmo e tom.' },
        { voiceId: 'pulso', baseId: 'cais', reason: 'Ritmos parecidos e tons que combinam.' },
      ] },
    },
  },
  mashupAlone: { title: 'Mashup · nenhum par combina', state: { ...calm, mashup: { kind: 'choosing', pairs: [] } } },
  downloading: {
    title: 'Mashup · baixando o modelo', state: { ...separating, mashup: { ...separating.mashup, step: 'downloading', bytes: 84_141_911 } },
  },
  separating: { title: 'Mashup · separando', state: separating },
  building: { title: 'Mashup · montando', state: { ...separating, mashup: { ...separating.mashup, step: 'building', progress: 0.93 } } },
  mashupReady: {
    title: 'Mashup · pronto',
    state: {
      ...calm,
      queue: [...calm.queue, { ...queued({ id: 'mashup', name: 'Voz de Maré com a base de Lume', seconds: 24 }), fixed: true }],
      notices: [{ id: 'mashup', tone: 'success', text: 'Mashup adicionado ao fim da fila.', actions: ['undo', 'dismiss'] }],
    },
  },
  mashupFailed: {
    title: 'Mashup · erro',
    state: {
      ...calm,
      notices: [{ id: 'mashup', tone: 'error', text: 'Não foi possível separar as músicas.', actions: ['retry', 'dismiss'] }],
    },
  },
  bridged: {
    title: 'Mashup · ligação na fila',
    state: {
      ...calm,
      queue: [
        queued(brisa),
        { id: 'm1', name: 'Voz de Brisa com a base de Lume', seconds: 20, ready: true,
          transitionBlocked: 'O mashup liga as duas músicas sem troca.', bridge: { voice: 'Brisa', base: 'Lume' } },
        { ...queued(lume), transition: undefined, transitionBlocked: 'O mashup liga as duas músicas sem troca.' },
        queued(pulso),
      ],
    },
  },
  bridgeNext: {
    title: 'Mashup · ligação em A seguir',
    state: {
      ...calm,
      queue: [
        { id: 'm0', name: 'Voz de Maré com a base de Brisa', seconds: 20, ready: true,
          transitionBlocked: 'O mashup liga as duas músicas sem troca.', bridge: { voice: 'Maré', base: 'Brisa' } },
        { ...queued(brisa), transition: undefined, transitionBlocked: 'O mashup liga as duas músicas sem troca.' },
        queued(lume),
        queued(pulso),
      ],
    },
  },
  bridgePlaying: {
    title: 'Mashup · ponte tocando',
    state: {
      ...calm,
      playback: {
        state: 'playing',
        song: { id: 'm0', name: 'Voz de Maré com a base de Brisa', seconds: 20 },
        position: 8,
        bridge: { voice: 'Maré', base: 'Brisa' },
      },
      queue: [
        { ...queued(brisa), transition: undefined, transitionBlocked: 'O mashup liga as duas músicas sem troca.' },
        queued(lume),
        queued(pulso),
      ],
    },
  },
  editingMashup: {
    title: 'Mudar transição · com Mashup',
    state: {
      ...editing,
      editor: { ...editing.editor, suggestion: undefined, mashup: { voiceId: 'mare', reason: 'Mesmo ritmo e tom.' } },
    },
  },
  editingBridge: {
    title: 'Mudar transição · voltar de um Mashup',
    state: {
      ...calm,
      queue: [
        { id: 'm0', name: 'Voz de Maré com a base de Brisa', seconds: 20, ready: true,
          transitionBlocked: 'O mashup liga as duas músicas sem troca.', bridge: { voice: 'Maré', base: 'Brisa' } },
        { ...queued(brisa), transition: undefined, transitionBlocked: 'O mashup liga as duas músicas sem troca.' },
        queued(lume),
      ],
      editor: { ...editing.editor, suggestion: undefined, mashup: { voiceId: 'mare', bridgeId: 'm0' } },
    },
  },
  shuffled: { title: 'Aleatório ligado', state: { ...calm, automaticOrder: undefined, shuffle: true } },
  suggestionsOff: { title: 'Sugestões desligadas', state: { ...calm, suggestionsOn: false } },
  editing: { title: 'Mudar transição', state: editing },
  editingFade: { title: 'Mudar transição · Subida', state: editingFade },
  editingApart: {
    title: 'Mudar transição · velocidades distantes',
    state: {
      ...editingFade,
      editor: { ...editingFade.editor, choices: { ...choices, crossfade: apart, bassSwap: apart } },
    },
  },
  refused: {
    title: 'Ações que não podem acontecer agora',
    state: {
      ...calm,
      project: { name: 'Fim de tarde', unsaved: true },
      blocked: {
        undo: 'Este trecho já tocou. Pause a música para desfazer.',
        redo: 'Nada para refazer.',
        next: 'A troca começa em instantes.',
      },
      queue: [{ ...queued(brisa), blocked: 'A troca para esta música já vai começar.' }, queued(lume), queued(pulso)],
    },
  },
  missing: {
    title: 'Músicas sem arquivo',
    state: { ...calm, project: { name: 'Fim de tarde', unsaved: false, missing: ['Aurora', 'Maré alta'] } },
  },
  recovery: {
    title: 'Recuperar a última mixagem',
    state: {
      ...calm,
      project: { unsaved: false, offer: { id: 'r1', kind: 'recovery', songCount: 8, copiedAt: daysAgo(0, 21, 40) } },
      playback: undefined,
      queue: [],
      blocked: { undo: 'Nada para desfazer.', redo: 'Nada para refazer.' },
    },
  },
  version: {
    title: 'Escolha entre a cópia automática e a versão salva',
    state: { ...calm, project: { name: 'Fim de tarde', unsaved: false,
      offer: { id: 'o1', kind: 'version', name: 'Praia', copiedAt: daysAgo(0, 21, 40), savedAt: daysAgo(1, 19, 5) } } },
  },
  closing: { title: 'Pergunta antes de fechar', state: { ...calm, project: { name: 'Fim de tarde', unsaved: true } } },
  first: { title: 'Primeira versão', state: first(calm) },
  firstEmpty: { title: 'Primeira versão · vazia', state: nothing },
  played: { title: 'Primeira versão · três já tocaram', state: { ...first(calm), played: [cais, vento, farol] } },
  last: {
    title: 'Primeira versão · a última tocando',
    state: { ...first(calm), blocked: { next: 'Não há outra música na fila.' }, queue: [], played: [cais, vento, farol] },
  },
  volume: { title: 'Volume em 80%', state: { ...first(calm), output: { volumeDb: volumeAt(80), muted: false } } },
  muted: { title: 'Volume no mudo', state: { ...first(calm), output: { volumeDb: volumeAt(80), muted: true } } },
  dropping: { title: 'Primeira versão · arrastando arquivos', state: { ...nothing, dropping: true } },
  many: { title: 'Fila com 100 músicas', state: manySongs(100) },
  long: { title: 'Nomes muito longos', state: manySongs(10, true) },
} satisfies Record<string, { title: string, state: RoomState }>
