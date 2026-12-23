// What the keys do and what is said aloud, apart from the components so it can be tested without a browser.
import type { Playback, QueuedSong, RoomAction, RoomState, Suggestion, Transition, TransitionType } from './state'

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

/** The queue as it would be after the move, and the 1-based place of the song in it. */
export function preview(queue: QueuedSong[], { songId, afterId }: Move) {
  const songs = queue.filter(s => s.id !== songId)
  const index = songs.findIndex(s => s.id === afterId) + 1
  songs.splice(index, 0, ...queue.filter(s => s.id === songId))
  return { songs, place: index + 1 }
}

/** Where a song is now, as the start of a move. */
export function startMove(queue: QueuedSong[], songId: string): Move {
  return { songId, afterId: queue[queue.findIndex(s => s.id === songId) - 1]?.id }
}

/** The move to a place counted among the other songs. Nothing goes before a transition about to start. */
export function moveTo(queue: QueuedSong[], songId: string, index: number): Move {
  const others = queue.filter(s => s.id !== songId)
  const first = others.map(s => !!s.blocked).lastIndexOf(true) + 1
  return { songId, afterId: others[Math.min(Math.max(index, first), others.length) - 1]?.id }
}

export function moveKey({ key }: Key, move: Move, queue: QueuedSong[]): MoveStep | undefined {
  const name = queue.find(s => s.id === move.songId)?.name
  const { place } = preview(queue, move)
  const from = startMove(queue, move.songId)
  if (key === 'ArrowUp' || key === 'ArrowDown') {
    const next = moveTo(queue, move.songId, place - 1 + (key === 'ArrowUp' ? -1 : 1))
    return { move: next, say: `${name}, posição ${preview(queue, next).place} de ${queue.length}.` }
  }
  if (key === 'Escape') return { say: `${name} voltou para a posição ${preview(queue, from).place}.` }
  if (key !== 'Enter') return
  const say = `${name} ficou na posição ${place}.`
  return from.afterId === move.afterId ? { say } : { action: { type: 'moveSong', ...move }, say }
}

export function editKey(_key: Key, _edit?: { suggestion?: Suggestion, touched: boolean }): RoomAction | 'cancel' | undefined {
  return undefined
}

export function closest(_editor: Editor, _type: TransitionType, _beats: number): Transition | undefined {
  return undefined
}

export function applyDraft(_editor: Editor, _draft: Transition): RoomAction | undefined {
  return undefined
}

function sound(playback?: Playback) {
  if (!playback || playback.state === 'stopped') return ''
  if (playback.state === 'paused') return 'Em pausa.'
  const { song, mix } = playback
  return mix ? `Trocando de ${song.name} para ${mix.to.name}.` : `Tocando ${song.name}.`
}

/** What a screen reader says when the state changes. Empty when there is nothing worth saying. */
export function announcement(before: RoomState, after: RoomState): string {
  if (before === after) return ''
  const said = after.notices.filter(n => !before.notices.some(b => b.id === n.id && b.text === n.text)).map(n => n.text)
  const now = sound(after.playback)
  if (now && now !== sound(before.playback)) said.push(now)
  if (!before.playback && after.playback?.state === 'stopped') said.push(`${after.playback.song.name} já pode tocar.`)
  if (before.queue !== after.queue && before.queue.some(s => !s.ready) && after.queue.length && after.queue.every(s => s.ready))
    said.push('Todas as músicas estão prontas.')
  for (const action of ['play', 'next', 'undo', 'redo'] as const) {
    const reason = after.blocked[action]
    if (reason && reason !== before.blocked[action]) said.push(reason)
  }
  return said.join(' ')
}
