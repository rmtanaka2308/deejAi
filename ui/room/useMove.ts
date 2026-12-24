import { useEffect, useRef, useState, type KeyboardEvent, type MouseEvent, type PointerEvent } from 'react'
import { editKey, moveKey, moveTo, preview, startMove, type Key, type Move } from './rules'
import type { QueuedSong, RoomAction, Suggestion } from './state'

/** Moving a song: by dragging its button, or by pressing it and using the arrows. */
export function useMove(
  queue: QueuedSong[], act: (action: RoomAction) => void, say: (text: string) => void, suggestion?: Suggestion,
) {
  const [move, setMove] = useState<Move>()
  const [touched, setTouched] = useState(false)
  const list = useRef<HTMLOListElement>(null)
  const stopDrag = useRef<() => void>(undefined)
  const dragged = useRef(false)
  // A song can start to play while it is being moved, and then there is nothing left to move.
  const moving = move && queue.some(s => s.id === move.songId && !s.blocked) ? move : undefined
  const latest = useRef({ queue, act, say, moving, touched, suggestion })
  useEffect(() => { latest.current = { queue, act, say, moving, touched, suggestion } })

  // Known at once, because a quick drag can end before React draws its last step.
  function change(next?: Move, touched = true) {
    Object.assign(latest.current, { moving: next, touched })
    setMove(next)
    setTouched(touched)
  }

  /** Accepting changes the order, so there is no place left to confirm. After dismissing, the move goes on. */
  function answer(action: RoomAction) {
    if (action.type === 'acceptSuggestion') {
      stopDrag.current?.()
      change()
    }
    latest.current.act(action)
  }

  function press(key: Key) {
    const now = latest.current
    const step = now.moving && moveKey(key, now.moving, now.queue)
    if (!step) return false
    if (!step.move) stopDrag.current?.()
    change(step.move)
    if (step.action) now.act(step.action)
    now.say(step.say)
    return true
  }
  useEffect(() => {
    if (!move || moving) return
    stopDrag.current?.()
    setMove(undefined)
  }, [move, moving])
  useEffect(() => () => stopDrag.current?.(), [])
  useEffect(() => {
    if (move && !stopDrag.current) document.activeElement?.closest('li')?.scrollIntoView({ block: 'nearest' })
  }, [move])

  function follow(songId: string, y: number) {
    const { queue, moving } = latest.current
    const rows = [...list.current!.children].filter(row => row.getAttribute('data-song') !== songId)
    const index = rows.filter(row => {
      const { top, height } = row.getBoundingClientRect()
      return top + height / 2 < y
    }).length
    const next = moveTo(queue, songId, index)
    if (moving?.afterId !== next.afterId || moving?.songId !== songId) change(next)
  }

  function onPointerDown(event: PointerEvent, songId: string) {
    dragged.current = false
    if (event.button !== 0) return
    const start = event.clientY
    let y = start
    // The list scrolls by itself while the pointer waits near its edge.
    const timer = setInterval(() => {
      if (!dragged.current) return
      const { top, bottom } = list.current!.getBoundingClientRect()
      const edge = (bottom - top) / 8
      const speed = y < top + edge ? -1 : y > bottom - edge ? 1 : 0
      if (!speed) return
      list.current!.scrollTop += speed * edge / 4
      follow(songId, y)
    }, 40)
    const listening = new AbortController()
    stopDrag.current = () => {
      clearInterval(timer)
      listening.abort()
      stopDrag.current = undefined
    }
    // On the window, because the button leaves the page for a moment when its row changes place.
    addEventListener('pointermove', event => {
      y = event.clientY
      if (!dragged.current && Math.abs(y - start) < 4) return
      dragged.current = true
      follow(songId, y)
    }, listening)
    // Without a drag, the click that follows decides whether the move starts or ends.
    const end = (key: string) => () => {
      stopDrag.current?.()
      if (dragged.current) press({ key })
    }
    addEventListener('pointerup', end('Enter'), listening)
    addEventListener('pointercancel', end('Escape'), listening)
  }

  /** Always the same function, or every row would be drawn again with each change of the queue. */
  const [handlers] = useState(() => (song: QueuedSong) => ({
    onPointerDown: (event: PointerEvent) => onPointerDown(event, song.id),
    onClick(event: MouseEvent<HTMLButtonElement>) {
      // The click that ends a drag is not a request to move with the arrows.
      if (event.detail && dragged.current) return
      // Some browsers do not focus a clicked button, so another song may still be moving. Its move is dropped.
      if (latest.current.moving?.songId === song.id && press({ key: 'Enter' })) return
      event.currentTarget.focus()
      const { queue, say, suggestion } = latest.current
      const from = startMove(queue, song.id)
      change(from, false)
      say(`Movendo ${song.name}, posição ${preview(queue, from).place} de ${queue.length}. ` + (suggestion
        ? 'Use as setas para cima e para baixo e Enter para confirmar. Tab aceita a sugestão e Esc a dispensa.'
        : 'Use as setas para cima e para baixo, Enter para confirmar e Esc para cancelar.'))
    },
    onKeyDown(event: KeyboardEvent) {
      const { moving, touched, suggestion } = latest.current
      const asked = moving && editKey(event, { suggestion, touched })
      if (asked && asked !== 'cancel') answer(asked)
      else if (!press(event)) return
      event.preventDefault()
    },
    onBlur() { press({ key: 'Escape' }) },
  }))

  return {
    list, moving, answer, handlers,
    /** Tab and Esc answer the suggestion until the first arrow or drag. */
    keys: !!moving && !touched && !!suggestion,
    songs: moving ? preview(queue, moving).songs : queue,
  }
}
