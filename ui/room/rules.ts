// What the keys do and what is said aloud, apart from the components so it can be tested without a browser.
import type { Duration, Notice, Playback, QueuedSong, RoomAction, RoomState, Song, Suggestion, Transition, TransitionType } from './state'
import { longTransition, mashupStep, suggestionsOff } from './texts'

type Editor = NonNullable<RoomState['editor']>
export type Key = { key: string, shiftKey?: boolean, ctrlKey?: boolean, altKey?: boolean, metaKey?: boolean, repeat?: boolean }

/** A song being moved and the song it would come after. Without `afterId`, it would be the first. */
export type Move = { songId: string, afterId?: string }
/** Without `move`, the move is over. `say` is read aloud. */
export type MoveStep = { move?: Move, action?: RoomAction, say: string }

/** Keys that work anywhere on the screen. `onControl` is true when the focus is on a button or field. */
export function screenKey(key: Key, onControl: boolean, { blocked, playback }: RoomState): RoomAction | undefined {
  if (key.altKey) return
  if (key.ctrlKey || key.metaKey) {
    const letter = key.key.toLowerCase()
    const type = letter === 'z' && !key.shiftKey ? 'undo' : letter === 'y' || letter === 'z' ? 'redo' : undefined
    return type && !blocked[type] ? { type } : undefined
  }
  if (key.key !== ' ' || key.repeat || onControl || !playback) return
  if (playback.state === 'playing') return { type: 'pause' }
  return blocked.play ? undefined : { type: 'play' }
}

/** A jump along the song is refused while the songs change, and when the change is about to start. */
export const seekWaits = ({ playback, queue }: { playback?: { mix?: object }, queue: { blocked?: string }[] }) =>
  !!playback?.mix || !!queue[0]?.blocked

/**
 * The songs change in a few seconds. A transition that was asked for waits for the next bar, up to 4.7 s in slow songs
 * (ADR 0009), and who asked for it still hears the other song.
 */
export const changeIsComing = ({ playback, queue }: Pick<RoomState, 'playback' | 'queue'>) =>
  !!queue[0]?.ready && playback?.change !== undefined && !playback.mix && playback.change - playback.position <= 5

/**
 * How far a jump goes. The rest is left so that the change is heard, and the last song does not stop at once. A change
 * on the beat starts sooner, and in the 2 seconds before any change nothing can be different.
 */
export const lastPoint = (seconds: number, change = seconds) => Math.max(0, Math.min(seconds - 5, change - 2))

/** The point a key asks for, in seconds. Near the end of the song, going forward does nothing. */
export function seekKey({ key, ctrlKey, altKey, metaKey }: Key, now: number, last: number) {
  if (ctrlKey || altKey || metaKey) return
  if (key === 'Home') return 0
  if (key === 'ArrowLeft' || key === 'ArrowDown') return Math.max(0, Math.min(last, now - 5))
  if (now > last) return
  if (key === 'End') return last
  if (key === 'ArrowRight' || key === 'ArrowUp') return Math.min(last, now + 5)
}

const silence = -120
/**
 * The volume of a place of the slider, from 0 to 100. The sound follows the cube of the place, because with a straight
 * line almost all the change that the ear hears would be in the first part.
 */
export const volumeAt = (place: number) => place <= 0 ? silence : 60 * Math.log10(place / 100)
export const volumePlace = (volumeDb: number) => volumeDb <= silence ? 0 : Math.round(100 * 10 ** (volumeDb / 60))

/** Songs shown as rows of the queue, without bridge mashups that only link two neighbors. */
export const visibleQueue = (queue: QueuedSong[]) => queue.filter(s => !s.bridge)

/** The next song after the current one, skipping a bridge mashup that joins them. */
export const nextSongOf = (queue: QueuedSong[]) => queue[0]?.bridge ? queue[1] : queue[0]

/** Contiguous slice of songs joined by active bridge mashups containing `songId`. */
export function bridgeBlock(queue: QueuedSong[], songId: string) {
  const index = queue.findIndex(s => s.id === songId)
  if (index < 0) return { first: -1, last: -1, songs: [] as QueuedSong[] }
  const isBridgeAt = (i: number) => i > 0 && i + 1 < queue.length && !!queue[i]?.bridge
  let first = index, last = index
  if (isBridgeAt(index)) {
    first = index - 1
    last = index + 1
  }
  while (first >= 2 && isBridgeAt(first - 1)) first -= 2
  while (last + 2 < queue.length && isBridgeAt(last + 1)) last += 2
  return { first, last, songs: queue.slice(first, last + 1) }
}

/** Whether inserting at visible position `index` among `queue` (excluding `excludeIds`) splits a mashup block. */
export function splitsBridge(queue: QueuedSong[], index: number, excludeIds?: Set<string>): boolean {
  const remaining = excludeIds ? queue.filter(s => !excludeIds.has(s.id)) : queue
  if (index === 0) return !!remaining[0]?.bridge
  const others = visibleQueue(remaining)
  if (index <= 0 || index >= others.length) return false
  const before = remaining.findIndex(s => s.id === others[index - 1].id)
  return before >= 0 && !!remaining[before + 1]?.bridge
}

/** The queue as it would be after the move, and the 1-based visible place of the moved song (or block start) in it. */
export function preview(queue: QueuedSong[], { songId, afterId }: Move) {
  const block = bridgeBlock(queue, songId)
  const ids = new Set(block.songs.map(s => s.id))
  const songs = queue.filter(s => !ids.has(s.id))
  const index = songs.findIndex(s => s.id === afterId) + 1
  songs.splice(index, 0, ...block.songs)
  const anchor = block.songs[0]?.id ?? songId
  const place = visibleQueue(songs).findIndex(s => s.id === anchor) + 1
  return { songs, place: place || index + 1 }
}

/** Where a song (or its mashup block) is now, as the start of a move. */
export function startMove(queue: QueuedSong[], songId: string): Move {
  const block = bridgeBlock(queue, songId)
  const first = block.first >= 0 ? block.first : queue.findIndex(s => s.id === songId)
  return { songId, afterId: queue[first - 1]?.id }
}

/** The first place a song can go to, counted among the other visible songs. Nothing goes before a transition about to start. */
export function firstFree(queue: QueuedSong[], songId: string) {
  const ids = new Set(bridgeBlock(queue, songId).songs.map(s => s.id))
  ids.add(songId)
  return queue.filter(s => !s.bridge && !ids.has(s.id)).map(s => !!s.blocked).lastIndexOf(true) + 1
}

/** The move to a place counted among the other visible songs, or to the closest one that is free and does not split a mashup. */
export function moveTo(queue: QueuedSong[], songId: string, index: number, direction = 0): Move {
  const block = bridgeBlock(queue, songId)
  const ids = new Set(block.songs.map(s => s.id))
  ids.add(songId)
  const others = queue.filter(s => !s.bridge && !ids.has(s.id))
  const min = firstFree(queue, songId)
  let target = Math.min(Math.max(index, min), others.length)
  if (splitsBridge(queue, target, ids)) {
    if (direction < 0) {
      while (target > min && splitsBridge(queue, target, ids)) target--
      while (target < others.length && splitsBridge(queue, target, ids)) target++
    } else if (direction > 0) {
      while (target < others.length && splitsBridge(queue, target, ids)) target++
      while (target > min && splitsBridge(queue, target, ids)) target--
    } else {
      let up = target, down = target
      while (up > min && splitsBridge(queue, up, ids)) up--
      while (down < others.length && splitsBridge(queue, down, ids)) down++
      const upOk = !splitsBridge(queue, up, ids) && up >= min
      const downOk = !splitsBridge(queue, down, ids) && down <= others.length
      target = upOk && (!downOk || target - up <= down - target) ? up : downOk ? down : target
    }
  }
  const home = startMove(queue, songId)
  // Returning to its own visual spot keeps any adjacent bridge intact instead of splitting it.
  if (queue.some(s => s.id === songId) && preview(queue, home).place - 1 === target) return home
  if (target === 0) return { songId, afterId: queue[0]?.bridge && queue[0].blocked ? queue[0].id : undefined }
  return { songId, afterId: others[target - 1]?.id }
}

/** The move after the queue changes. If the song before the place left, the closest one before it that stayed counts. */
export function keepPlace(before: QueuedSong[], after: QueuedSong[], move: Move): Move {
  const stayed = (id?: string) => after.some(s => s.id === id)
  if (!move.afterId || stayed(move.afterId)) return move
  const { songs, place } = preview(before, move)
  const visible = visibleQueue(songs)
  const afterId = visible.slice(0, place - 1).reverse().find(s => stayed(s.id))?.id
  return moveTo(after, move.songId, preview(after, { songId: move.songId, afterId }).place - 1)
}

export function moveKey({ key }: Key, move: Move, queue: QueuedSong[]): MoveStep | undefined {
  const name = queue.find(s => s.id === move.songId)?.name
  const { place } = preview(queue, move)
  const from = startMove(queue, move.songId)
  const count = visibleQueue(queue).length
  if (key === 'ArrowUp' || key === 'ArrowDown') {
    const dir = key === 'ArrowUp' ? -1 : 1
    const next = moveTo(queue, move.songId, place - 1 + dir, dir)
    return { move: next, say: `${name}, posição ${preview(queue, next).place} de ${count}.` }
  }
  if (key === 'Escape') return { say: `${name} voltou para a posição ${preview(queue, from).place}.` }
  if (key !== 'Enter') return
  const say = `${name} ficou na posição ${place}.`
  return from.afterId === move.afterId ? { say } : { action: { type: 'moveSong', ...move }, say }
}

/**
 * Tab and Esc while something is being edited: a song being moved or a transition being changed.
 * `touched` turns true at the first change by hand, and from then on the suggestion is ignored.
 */
export function editKey(
  { key, shiftKey, ctrlKey, altKey, metaKey }: Key, edit?: { suggestion?: Suggestion, touched: boolean },
): RoomAction | 'cancel' | undefined {
  if (!edit || ctrlKey || altKey || metaKey) return
  const suggestionId = edit.touched ? undefined : edit.suggestion?.id
  if (key === 'Tab' && !shiftKey && suggestionId) return { type: 'acceptSuggestion', suggestionId }
  if (key === 'Escape') return suggestionId ? { type: 'dismissSuggestion', suggestionId } : 'cancel'
}

/**
 * The same transition if its duration still fits, or the closest one. The gap is in seconds, which is what the
 * person sees. Beats do not compare between types: in a `fade` they are only a part of the passage.
 */
export function closest({ choices }: Editor, wanted: Transition, type = wanted.type): Transition {
  const { durations } = choices[type]
  const same = type === wanted.type && durations.find(d => d.beats === wanted.beats)
  const gap = (duration: Duration) => Math.abs(duration.seconds - wanted.seconds)
  const [best] = same ? [same] : [...durations].sort((a, b) => gap(a) - gap(b))
  return { type, ...best ?? { beats: 0, seconds: 0 } }
}

/** The transition after choosing a type. `picked` is the last duration the person chose by hand in this edit. */
export function changeType(editor: Editor, type: TransitionType, picked?: Transition): Transition {
  if (picked) return closest(editor, picked, type)
  if (type === editor.transition.type) return closest(editor, editor.transition)
  const { durations, usual } = editor.choices[type]
  return { type, ...durations.find(d => d.beats === usual) ?? durations[0] ?? { beats: 0, seconds: 0 } }
}

export type EditorDraft = Transition | 'mashup'

/** What the Apply button asks for. Without a change there is no edit, or undo would have a step that does nothing. */
export function applyDraft({ songId, transition, mashup }: Editor, draft: EditorDraft): RoomAction {
  if (draft === 'mashup') {
    if (mashup?.bridgeId) return { type: 'cancelTransition' }
    return { type: 'makeMashup', voiceId: mashup!.voiceId, baseId: songId }
  }
  if (!mashup?.bridgeId && draft.type === transition.type && draft.beats === transition.beats)
    return { type: 'cancelTransition' }
  return { type: 'applyTransition', songId, transition: { type: draft.type, beats: draft.beats } }
}

/** Every song of the Sala, in the order in which they play. */
export const songsOf = ({ played = [], playback, queue }: {
  played?: Song[], playback?: { song: Song, mix?: { to: Song } }, queue: Song[]
}): Song[] => [...played, ...playback ? [playback.song] : [], ...playback?.mix ? [playback.mix.to] : [], ...queue]

/** One suggestion at a time: an open editor hides the one of the queue. */
export const queueSuggestion = ({ editor, suggestion }: Pick<RoomState, 'editor' | 'suggestion'>) =>
  editor ? undefined : suggestion

function sound(playback?: Playback) {
  if (!playback || playback.state === 'stopped') return ''
  if (playback.state === 'paused') return 'Em pausa.'
  const { song, mix } = playback
  return mix ? `Trocando de ${song.name} para ${mix.to.name}.` : `Tocando ${song.name}.`
}

const list = new Intl.ListFormat('pt-BR')

function missingText(missing: string[], allMissing?: boolean) {
  const names = list.format(missing.map(name => `“${name}”`)), one = missing.length === 1
  return [
    `Não encontramos o arquivo ${one ? 'da música' : `de ${missing.length} músicas:`} ${names}.`,
    `${one ? 'Ela fica' : 'Elas ficam'} em silêncio${allMissing ? '' : ', e as outras tocam normalmente'}.`,
    'Se você mudou algo na pasta do projeto, coloque de volta e abra o projeto de novo.',
    `Se não, adicione ${one ? 'a música' : 'as músicas'} outra vez.`,
  ].join(' ')
}

/** The notice of an action that the engine did not take. Each one has its own id. */
export const refusalId = 'refusal-'
export const isRefusal = ({ id }: Notice) => id.startsWith(refusalId)

/** The notice about the songs without a file. The Sala gives other ids to its own notices. */
export const missingNotice = 'missing'

/** All the notices on the screen. The one about the automatic copies has no button, because it goes away by itself. */
export function allNotices(notices: Notice[], { copyProblem, missing, allMissing }: Partial<NonNullable<RoomState['project']>> = {}): Notice[] {
  const own: Notice[] = []
  if (copyProblem) own.push({ id: 'copyProblem', tone: 'warning', text: copyProblem })
  if (missing?.length)
    own.push({ id: missingNotice, tone: 'warning', text: missingText(missing, allMissing), actions: ['dismiss'] })
  return own.length ? [...own, ...notices] : notices
}

/** The step of the mashup that is being made, without its progress. */
const making = ({ mashup }: RoomState) => mashup?.kind === 'making' ? mashupStep(mashup) + '.' : ''

/** What a screen reader says when the state changes. Empty when there is nothing worth saying. */
export function announcement(before: RoomState, after: RoomState): string {
  if (before === after) return ''
  const [old, shown] = [before, after].map(s => allNotices(s.notices, s.project))
  const said = shown.filter(n => !old.some(b => b.id === n.id && b.text === n.text)).map(n => n.text)
  const step = making(after)
  if (step && step !== making(before)) said.push(step)
  const now = sound(after.playback)
  if (now && now !== sound(before.playback)) said.push(now)
  if (!before.playback && after.playback?.state === 'stopped') said.push(`${after.playback.song.name} já pode tocar.`)
  // Without a state from the engine yet, nobody turned them on.
  const turned = before.suggestionsOn !== undefined && before.suggestionsOn !== after.suggestionsOn
  if (turned) said.push(after.suggestionsOn ? 'Sugestões ativadas.' : suggestionsOff)
  const last = queueSuggestion(before), next = queueSuggestion(after)
  if (next && next.id !== last?.id)
    said.push(`Sugestão para a próxima: ${next.song.name}. ${next.reason} Transição: ${longTransition(next.transition)}.`)
  // An open editor only hides it.
  if (last && !after.suggestion && !turned) {
    const [first] = before.queue
    // The song also gets there when the one before it starts to play, and then nobody accepted anything.
    const accepted = after.queue[0]?.id === last.song.id && first.id !== last.song.id && after.queue.some(s => s.id === first.id)
    said.push(accepted ? `${last.song.name} ficou em primeiro.` : 'Sugestão retirada.')
  }
  const { songId, suggestion } = after.editor ?? {}
  if (suggestion && suggestion.id !== before.editor?.suggestion?.id)
    said.push(`Sugestão de transição: ${longTransition(suggestion.transition)}. ${suggestion.reason}`,
      // Later the person may have changed something already, and then the keys do something else.
      ...songId === before.editor?.songId ? [] : ['Tab aceita e Esc dispensa.'])
  if (songId && songId === before.editor?.songId && before.editor.suggestion && !suggestion) said.push('Sugestão retirada.')
  if (before.queue !== after.queue && before.queue.some(s => !s.ready) && after.queue.length && after.queue.every(s => s.ready))
    said.push('Todas as músicas estão prontas.')
  for (const action of ['play', 'next', 'undo', 'redo'] as const) {
    const reason = after.blocked[action]
    if (reason && reason !== before.blocked[action]) said.push(reason)
  }
  return said.join(' ')
}
