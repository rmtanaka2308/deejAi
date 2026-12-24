// Moves a song while the queue changes. React keeps the state as in the app, but the hook draws nothing, so there is no
// page: what the pointer does to the rows is told by hand, and selfTest/testScreen.tsx tries it in a real one.
import { act, type FocusEvent, type KeyboardEvent } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, beforeEach, expect, it, vi } from 'vitest'
import { manySongs } from './scenes'
import type { QueuedSong, RoomAction } from './state'
import type { useDrag } from './useDrag'
import { useMove } from './useMove'

type Moves = Parameters<typeof useDrag>[1]
const pointer = vi.hoisted(() => ({} as { moves: Moves, busy: boolean }))
vi.mock('./useDrag', () => ({
  useDrag(_list: unknown, moves: Moves) {
    pointer.moves = moves
    // `follow` does nothing, as in the instant when the page has changed and the pointer was not looked at again.
    return { press() {}, follow() {}, cancel() {}, busy: () => pointer.busy }
  },
}))
vi.mock('./useSlide', () => ({ useSlide() {} }))

/** What React asks of a page to run a component that draws nothing. */
const page = { nodeType: 9, addEventListener() {}, removeEventListener() {}, activeElement: null }
const place = () => ({ nodeType: 1, tagName: 'DIV', ownerDocument: page, addEventListener() {}, removeEventListener() {} })

let close = () => {}
beforeEach(() => {
  pointer.busy = false
  vi.stubGlobal('window', { HTMLIFrameElement: class {} })
  vi.stubGlobal('document', page)
  vi.stubGlobal('IS_REACT_ACT_ENVIRONMENT', true)
})
afterEach(() => {
  close()
  vi.unstubAllGlobals()
})

const all = manySongs(5).queue
const [a, b, c, d, e] = all.map(({ id }) => id)
const without = (...gone: string[]) => all.filter(({ id }) => !gone.includes(id))

function open(first: QueuedSong[]) {
  const root = createRoot(place() as unknown as Element), asked: RoomAction[] = []
  let now: ReturnType<typeof useMove>
  function Probe({ queue }: { queue: QueuedSong[] }) {
    now = useMove(queue, action => asked.push(action), () => {})
    return null
  }
  const show = (queue: QueuedSong[]) => act(() => root.render(<Probe queue={queue} />))
  show(first)
  close = () => act(() => root.unmount())
  return {
    show, asked,
    /** The songs in the order the person sees. */
    get seen() { return now.songs.map(({ id }) => id) },
    /** Presses keys on the row of a song. */
    keys(songId: string, ...keys: string[]) {
      const song = now.songs.find(({ id }) => id === songId)!, row = {}
      for (const key of keys) act(() => now.handlers(song)
        .onKeyDown({ key, target: row, currentTarget: row, preventDefault() {} } as unknown as KeyboardEvent))
    },
    blur(songId: string) {
      const song = now.songs.find(({ id }) => id === songId)!, row = {}
      act(() => now.handlers(song).onBlur({ target: row, currentTarget: row } as unknown as FocusEvent))
    },
    /** Takes a song and carries it to a place counted among the others. */
    carry(song: QueuedSong, to: number) {
      pointer.busy = true
      act(() => { pointer.moves.start(); pointer.moves.open(song); pointer.moves.open(song, to) })
    },
    drop() {
      act(() => pointer.moves.end('Enter'))
      pointer.busy = false
    },
  }
}

// `to` is the place of the last song of five, counted among the others.
const cases: [string, { to: number, gone: string[][], seen: string[], after?: string }][] = [
  ['the song before the place leaves', { to: 2, gone: [[b]], seen: [a, e, c, d], after: a }],
  ['the song before the place was the first', { to: 1, gone: [[a]], seen: [e, b, c, d] }],
  ['two songs before the place leave together', { to: 3, gone: [[b, c]], seen: [a, e, d], after: a }],
  ['two songs before the place leave one after the other', { to: 3, gone: [[c], [b, c]], seen: [a, e, d], after: a }],
  ['every song before the place leaves', { to: 2, gone: [[b], [a, b]], seen: [e, c, d] }],
  ['another song before the place leaves', { to: 2, gone: [[a]], seen: [b, e, c, d], after: b }],
]

it.each(cases)('keeps the place chosen with the arrows when %s', (_, { to, gone, seen, after }) => {
  const queue = open(all)
  queue.keys(e, 'Enter', ...Array<string>(4 - to).fill('ArrowUp'))
  for (const ids of gone) queue.show(without(...ids))
  expect(queue.seen).toEqual(seen)
  queue.keys(e, 'Enter')
  expect(queue.asked).toEqual([{ type: 'moveSong', songId: e, afterId: after }])
  expect(queue.seen).toEqual(seen)
})

it.each(cases)('keeps the place chosen with the pointer when %s', (_, { to, gone, seen, after }) => {
  const queue = open(all)
  queue.carry(all[4], to)
  for (const ids of gone) queue.show(without(...ids))
  expect(queue.seen).toEqual(seen)
  queue.drop()
  expect(queue.asked).toEqual([{ type: 'moveSong', songId: e, afterId: after }])
  expect(queue.seen).toEqual(seen)
})

it('does not go before a song whose transition is about to start when the one before the place leaves', () => {
  const queue = open(all)
  queue.keys(e, 'Enter', 'ArrowUp', 'ArrowUp', 'ArrowUp')
  queue.show(without(a).map(song => song.id === b ? { ...song, blocked: 'A troca vai começar.' } : song))
  expect(queue.seen).toEqual([b, e, c, d])
  queue.keys(e, 'Enter')
  expect(queue.asked).toEqual([{ type: 'moveSong', songId: e, afterId: b }])
})

it('leaves a song that did not move where it was when the one before it leaves', () => {
  const queue = open(all)
  queue.keys(c, 'Enter')
  queue.show(without(b))
  expect(queue.seen).toEqual([a, c, d, e])
  queue.keys(c, 'Enter')
  expect(queue.asked).toEqual([])
})

it('goes on from the place on the screen, and gives up to where the song came from', () => {
  const queue = open(all)
  queue.keys(e, 'Enter', 'ArrowUp', 'ArrowUp')
  queue.show(without(b))
  queue.keys(e, 'ArrowDown')
  expect(queue.seen).toEqual([a, c, e, d])
  queue.blur(e)
  expect(queue.seen).toEqual([a, c, d, e])
  expect(queue.asked).toEqual([])
})

it('keeps the place while the engine has not answered the move before', () => {
  const queue = open(all)
  // E goes after A, and D after E, which the engine does not know yet.
  queue.keys(e, 'Enter', 'ArrowUp', 'ArrowUp', 'ArrowUp', 'Enter')
  queue.keys(d, 'Enter', 'ArrowUp', 'ArrowUp')
  expect(queue.seen).toEqual([a, e, d, b, c])
  // The answer comes together with E starting to play.
  queue.show(without(e))
  expect(queue.seen).toEqual([a, d, b, c])
})
