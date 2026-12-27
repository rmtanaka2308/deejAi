// What the person writes in the chat before sending it: a text where some names point to a song or to a change between
// two songs. The names stay in the text as they are, and `mentions` tells where. Nothing here touches the page.
import type { ChatPiece } from '../contract.generated'
import type { RoomState } from '../room/state'

export type Mention = Exclude<ChatPiece, { kind: 'text' }>
/** `at` is the place of the @ in the text. In order, and never one over the other. */
export type Draft = { text: string, mentions: { at: number, piece: Mention }[] }
/** `detail` tells apart songs with the same name. */
export type Option = { piece: Mention, detail?: string }

export const nothing: Draft = { text: '', mentions: [] }
const end = ({ at, piece }: Draft['mentions'][number]) => at + 1 + piece.name.length

/**
 * The draft after the text changed to `text`, with the cursor right after the change. A name after the change only
 * moves. One that was changed goes back to being plain text.
 */
export function rewrite({ text: old, mentions }: Draft, text: string, cursor: number): Draft {
  // What is after the cursor was there before. This tells which letter is new when it is equal to the next one.
  let tail = 0
  while (tail < Math.min(old.length, text.length - cursor) && old.at(-1 - tail) === text.at(-1 - tail)) ++tail
  let head = 0
  while (head < Math.min(old.length, text.length) - tail && old[head] === text[head]) ++head
  return { text, mentions: mentions.flatMap(mention => end(mention) <= head ? [mention]
    : mention.at >= old.length - tail ? [{ ...mention, at: mention.at + text.length - old.length }] : []) }
}

/** The words after an @ that is not a name yet, up to the cursor. */
export function searched({ text, mentions }: Draft, cursor: number) {
  const at = cursor ? text.lastIndexOf('@', cursor - 1) : -1
  if (at < 0 || /\S/.test(text[at - 1] ?? ' ') || mentions.some(mention => mention.at < cursor && end(mention) > at)) return
  const words = text.slice(at + 1, cursor)
  return /^\s|\n/.test(words) ? undefined : { at, words }
}

/** Puts the name in the place of the search. `cursor` is where the person goes on writing. */
export function mention(draft: Draft, { at, words }: { at: number, words: string }, piece: Mention) {
  const after = draft.text.slice(at + 1 + words.length), name = '@' + piece.name, cursor = at + name.length + 1
  const { mentions } = rewrite(draft, draft.text.slice(0, at) + after, at)
  const moved = mentions.map(m => m.at < at ? m : { ...m, at: m.at + name.length + (after.startsWith(' ') ? 0 : 1) })
  return { cursor, draft: {
    text: draft.text.slice(0, at) + name + (after.startsWith(' ') ? '' : ' ') + after,
    mentions: [...moved, { at, piece }].sort((one, other) => one.at - other.at),
  } }
}

/** Takes a name out of the text, with the space after it. */
export function remove(draft: Draft, gone: Draft['mentions'][number]): Draft {
  const after = draft.text.slice(end(gone))
  return rewrite(draft, draft.text.slice(0, gone.at) + after.replace(/^ /, ''), gone.at)
}

/** What goes to the AI, without the spaces around it. */
export function pieces({ text, mentions }: Draft): ChatPiece[] {
  const found: ChatPiece[] = []
  let from = 0
  for (const mention of mentions) {
    found.push({ kind: 'text', text: text.slice(from, mention.at) }, mention.piece)
    from = end(mention)
  }
  found.push({ kind: 'text', text: text.slice(from) })
  const first = found[0], last = found.at(-1)!
  if (first.kind === 'text') first.text = first.text.trimStart()
  if (last.kind === 'text') last.text = last.text.trimEnd()
  return found.filter(piece => piece.kind !== 'text' || piece.text)
}

/** The songs of the Sala, from the one that plays, and then the changes that are still to come. */
export function options({ playback, played = [], queue }: Pick<RoomState, 'playback' | 'played' | 'queue'>): Option[] {
  const now = playback ? [playback.song, ...playback.mix ? [playback.mix.to] : []] : []
  const next = [...now, ...queue]
  const places = [
    ...now.map(song => ({ song, place: playback!.state === 'stopped' ? 'primeira' : 'tocando' })),
    ...queue.map((song, i) => ({ song, place: `${i + 1}ª da fila` })),
    ...played.map(song => ({ song, place: 'já tocou' })),
  ]
  return [
    ...places.map(({ song: { id, name, artist }, place }): Option =>
      ({ piece: { kind: 'song', id, name }, detail: [artist, place].filter(Boolean).join(' · ') })),
    ...next.slice(1).map((to, i): Option =>
      ({ piece: { kind: 'transition', fromId: next[i].id, toId: to.id, name: `${next[i].name} → ${to.name}` } })),
  ]
}

const target = (piece: Mention) => piece.kind === 'song' ? piece.id : piece.fromId + piece.toId
/** Whether what was mentioned is still in the Sala. The names may be equal, and the ids are not. */
export const isThere = (piece: Mention, all: Option[]) =>
  all.some(option => option.piece.kind === piece.kind && target(option.piece) === target(piece))

/** Without accents, capitals and arrows, because people write names in a hurry. */
export const plain = (text: string) => text.normalize('NFD').replace(/\p{M}/gu, '').toLowerCase().replace(/\s*(→|->)\s*|\s+/g, ' ').trim()
/** A song has the words anywhere in its name. A change only from its start, or each song would bring its neighbours. */
export function search(all: Option[], words: string) {
  const wanted = plain(words)
  return all.filter(({ piece }) => piece.kind === 'song' ? plain(piece.name).includes(wanted) : plain(piece.name).startsWith(wanted))
}
