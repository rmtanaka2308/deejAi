import { useEffect, useLayoutEffect, useRef, useState, type FocusEvent, type KeyboardEvent, type PointerEvent } from 'react'
import { editKey, firstFree, keepPlace, moveKey, moveTo, preview, startMove, visibleQueue, type Key, type Move } from './rules'
import type { QueuedSong, RoomAction, Suggestion } from './state'
import { useDrag } from './useDrag'
import { useSlide } from './useSlide'

const orderOf = (queue: QueuedSong[]) => queue.map(s => s.id).join()

/** Moving a song: by dragging its row, or by pressing Enter on it and using the arrows. `known` is the queue in the engine. */
export function useMove(
  known: QueuedSong[], act: (action: RoomAction) => void, say: (text: string) => void, suggestion?: Suggestion,
) {
  const [move, setMove] = useState<Move>()
  const [touched, setTouched] = useState(false)
  /** A move that the engine has not answered. The song stays there, or it would go back for an instant. */
  const [sent, setSent] = useState<{ move: Move, order: string }>()
  /** What scrolls: the rows of the queue and, below them, the songs that played. */
  const list = useRef<HTMLDivElement>(null)
  // Any new order is the answer, also an undo that brings the old one back later.
  const waiting = (songs: QueuedSong[]) => sent?.order === orderOf(songs)
  if (sent && !waiting(known)) setSent(undefined)
  const shown = (songs: QueuedSong[]) => sent && waiting(songs) ? preview(songs, sent.move).songs : songs
  const queue = shown(known)
  const [last, setLast] = useState(known)
  // While drawing, and not in an effect, or for an instant the song would be in a place that is gone.
  if (last !== known) {
    setLast(known)
    if (move) setMove(keepPlace(shown(last), queue, move))
  }
  // A song can start to play while it is being moved, and then there is nothing left to move.
  const moving = move && queue.some(s => s.id === move.songId && !s.blocked) ? move : undefined
  const latest = useRef({ known, queue, act, say, moving, touched, suggestion })
  // Together with the page. A later effect could bring back the place from before the last change().
  useLayoutEffect(() => { latest.current = { known, queue, act, say, moving, touched, suggestion } })

  useEffect(() => {
    if (!sent) return
    // If the engine refused it, the song goes back.
    const timer = setTimeout(() => setSent(undefined), 1000)
    return () => clearTimeout(timer)
  }, [sent])

  // Known at once, because a quick drag can end before React draws its last step.
  function change(next?: Move, touched = true) {
    Object.assign(latest.current, { moving: next, touched })
    setMove(next)
    setTouched(touched)
  }

  function press(key: Key) {
    const now = latest.current
    const step = now.moving && moveKey(key, now.moving, now.queue)
    if (!step) return false
    change(step.move)
    if (step.action?.type === 'moveSong') {
      setSent({ move: step.action, order: orderOf(now.known) })
      now.act(step.action)
    }
    now.say(step.say)
    return true
  }

  const drag = useDrag(list, {
    start() { press({ key: 'Escape' }) },
    free: ({ id }) => latest.current.queue.some(s => s.id === id && !s.blocked),
    open({ id }, place = -1) {
      const { queue, moving } = latest.current
      const can = place >= firstFree(queue, id)
      const next = can ? moveTo(queue, id, place) : startMove(queue, id)
      if (moving?.songId !== id || moving.afterId !== next.afterId) change(next)
      return can
    },
    end(key) { press({ key }) },
  })
  const { held } = drag
  useSlide(list, row => row.classList.contains('space') || row.getAttribute('data-song') === held?.song.id)
  // The songs may have changed places under a pointer that is still.
  useEffect(() => { drag.follow() }, [known])
  useEffect(() => {
    if (!move || moving) return
    drag.cancel()
    setMove(undefined)
  }, [move, moving])
  useEffect(() => {
    if (move && !drag.busy()) document.activeElement?.closest('li')?.scrollIntoView({ block: 'nearest' })
  }, [move])

  /** Accepting changes the order, so there is no place left to confirm. After dismissing, the move goes on. */
  function answer(action: RoomAction) {
    if (action.type === 'acceptSuggestion') {
      drag.cancel()
      change()
    }
    latest.current.act(action)
  }

  /** Always the same function, or every row would be drawn again with each change of the queue. */
  const [handlers] = useState(() => (song: QueuedSong) => ({
    tabIndex: 0,
    onPointerDown(event: PointerEvent) { if (!song.blocked) drag.press(event, song) },
    onKeyDown(event: KeyboardEvent) {
      const { queue, say, moving, touched, suggestion } = latest.current
      // The keys on Transição and Remover belong to them.
      if (event.target !== event.currentTarget || drag.busy()) return
      if (!moving) {
        if (event.key !== 'Enter' || event.repeat) return
        event.preventDefault()
        if (song.blocked) return say(song.blocked)
        const from = startMove(queue, song.id)
        change(from, false)
        return say(`Movendo ${song.name}, posição ${preview(queue, from).place} de ${visibleQueue(queue).length}. ` + (suggestion
          ? 'Use as setas para cima e para baixo e Enter para confirmar. Tab aceita a sugestão e Esc a dispensa.'
          : 'Use as setas para cima e para baixo, Enter para confirmar e Esc para cancelar.'))
      }
      const asked = editKey(event, { suggestion, touched })
      if (asked && asked !== 'cancel') answer(asked)
      else if (event.key === 'Enter' && event.repeat || !press(event)) return
      event.preventDefault()
    },
    onBlur(event: FocusEvent) { if (event.target === event.currentTarget && !drag.busy()) press({ key: 'Escape' }) },
  }))

  return {
    list, moving, answer, handlers, held, float: drag.float,
    /** Tab and Esc answer the suggestion until the first arrow or drag. */
    keys: !!moving && !touched && !!suggestion,
    songs: moving ? preview(queue, moving).songs : queue,
  }
}
