import { useEffect, useLayoutEffect, useRef, useState, type KeyboardEvent, type MouseEvent, type PointerEvent } from 'react'
import { holdPointer } from './holdPointer'
import { editKey, moveKey, moveTo, preview, startMove, type Key, type Move } from './rules'
import type { QueuedSong, RoomAction, Suggestion } from './state'
import { useSlide } from './useSlide'

/** What the pointer holds. `top` is where the row was in the list, and `y` where the pointer was on the page. */
type Drag = { songId: string, row: HTMLElement, top: number, y: number, scroll: number, now: number, stop: () => void }

const orderOf = (queue: QueuedSong[]) => queue.map(s => s.id).join()

/** Moving a song: by dragging its row, or by pressing its button and using the arrows. `known` is the queue in the engine. */
export function useMove(
  known: QueuedSong[], act: (action: RoomAction) => void, say: (text: string) => void, suggestion?: Suggestion,
) {
  const [move, setMove] = useState<Move>()
  const [touched, setTouched] = useState(false)
  const [lifted, setLifted] = useState(false)
  /** A move that the engine has not answered. The song stays there, or it would go back for an instant. */
  const [sent, setSent] = useState<{ move: Move, order: string }>()
  const list = useRef<HTMLOListElement>(null)
  const drag = useRef<Drag>(undefined)
  const dragged = useRef(false)
  // Any new order is the answer, also an undo that brings the old one back later.
  const waiting = sent?.order === orderOf(known)
  if (sent && !waiting) setSent(undefined)
  const queue = waiting ? preview(known, sent.move).songs : known
  // A song can start to play while it is being moved, and then there is nothing left to move.
  const moving = move && queue.some(s => s.id === move.songId && !s.blocked) ? move : undefined
  const latest = useRef({ known, queue, act, say, moving, touched, suggestion })
  useEffect(() => { latest.current = { known, queue, act, say, moving, touched, suggestion } })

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
    setLifted(!!drag.current)
  }

  /** Accepting changes the order, so there is no place left to confirm. After dismissing, the move goes on. */
  function answer(action: RoomAction) {
    if (action.type === 'acceptSuggestion') {
      drag.current?.stop()
      change()
    }
    latest.current.act(action)
  }

  function press(key: Key) {
    const now = latest.current
    const step = now.moving && moveKey(key, now.moving, now.queue)
    if (!step) return false
    if (!step.move) drag.current?.stop()
    change(step.move)
    if (step.action?.type === 'moveSong') {
      setSent({ move: step.action, order: orderOf(now.known) })
      now.act(step.action)
    }
    now.say(step.say)
    return true
  }
  useEffect(() => {
    if (!move || moving) return
    drag.current?.stop()
    setMove(undefined)
  }, [move, moving])
  useEffect(() => () => drag.current?.stop(), [])
  useEffect(() => {
    if (move && !drag.current) document.activeElement?.closest('li')?.scrollIntoView({ block: 'nearest' })
  }, [move])

  /** Puts the row under the pointer, wherever its place in the list is now. It never leaves the list. */
  function float() {
    // The song may have just left the queue, because it started to play.
    if (!drag.current?.row.isConnected || !dragged.current) return
    const { row, top, y, scroll, now } = drag.current
    const { lastElementChild, scrollTop } = list.current!
    const { offsetTop, offsetHeight } = lastElementChild as HTMLElement
    const wanted = Math.min(offsetTop + offsetHeight - row.offsetHeight, Math.max(0, top + now - y + scrollTop - scroll))
    row.style.transition = 'none'
    row.style.transform = `translateY(${wanted - row.offsetTop}px)`
    return wanted
  }
  useSlide(list, row => dragged.current && row === drag.current?.row)
  useLayoutEffect(() => { float() })

  function follow() {
    const top = float()
    if (top === undefined) return
    const { songId, row } = drag.current!
    const { queue, moving } = latest.current
    // It changes places with a song when it covers half of it.
    const index = [...list.current!.children].filter(other => {
      const { offsetTop, offsetHeight } = other as HTMLElement
      return other !== row && offsetTop + offsetHeight / 2 < (offsetTop < row.offsetTop ? top : top + row.offsetHeight)
    }).length
    const next = moveTo(queue, songId, index)
    if (moving?.afterId !== next.afterId || moving?.songId !== songId) change(next)
  }

  // The songs may have changed places under a pointer that is still.
  useEffect(() => { follow() }, [known])

  function lift(event: PointerEvent, songId: string) {
    const target = event.target as Element
    const grip = target.closest('.grip')
    // A finger on the row scrolls the list, so it only drags by the button.
    if (event.button !== 0 || !grip && (target.closest('button') || event.pointerType === 'touch')) return
    // One pointer at a time.
    if (drag.current) return
    // A move with the arrows ends here. On the button of the same song, the click confirms it.
    if (!grip || latest.current.moving?.songId !== songId) press({ key: 'Escape' })
    dragged.current = false
    const row = event.currentTarget as HTMLElement, { clientY } = event
    // The list scrolls by itself while the pointer waits near its edge.
    const timer = setInterval(() => {
      if (!dragged.current || !drag.current) return
      const { top, bottom } = list.current!.getBoundingClientRect()
      const edge = (bottom - top) / 8, { now } = drag.current
      const speed = now < top + edge ? -1 : now > bottom - edge ? 1 : 0
      if (speed) list.current!.scrollTop += speed * edge / 4
    }, 40)
    const listening = new AbortController()
    drag.current = {
      songId, row, top: row.offsetTop, y: clientY, scroll: list.current!.scrollTop, now: clientY,
      stop() {
        clearInterval(timer)
        listening.abort()
        drag.current = undefined
        // From here it slides to its place.
        row.style.transition = row.style.transform = ''
      },
    }
    // Without a drag, the click that follows decides whether the move starts or ends.
    const end = (key: string) => () => {
      if (!dragged.current || !press({ key })) drag.current?.stop()
    }
    holdPointer(event, listening, {
      move({ clientY: now }) {
        if (!drag.current || !dragged.current && Math.abs(now - clientY) < 4) return
        dragged.current = true
        drag.current.now = now
        follow()
      },
      drop: end('Enter'),
      cancel: end('Escape'),
    })
    list.current!.addEventListener('scroll', follow, listening)
    addEventListener('keydown', event => {
      if (event.key !== 'Escape' || !dragged.current) return
      event.preventDefault()
      end('Escape')()
    }, listening)
  }

  /** Always the same function, or every row would be drawn again with each change of the queue. */
  const [handlers] = useState(() => (song: QueuedSong) => ({
    row: { onPointerDown: (event: PointerEvent) => lift(event, song.id) },
    button: {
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
      // During a drag, the focus may leave because another pointer pressed something.
      onBlur() { if (!drag.current) press({ key: 'Escape' }) },
    },
  }))

  return {
    list, moving, answer, handlers,
    /** The song being moved is under the pointer. */
    lifted: !!moving && lifted,
    /** Tab and Esc answer the suggestion until the first arrow or drag. */
    keys: !!moving && !touched && !!suggestion,
    songs: moving ? preview(queue, moving).songs : queue,
  }
}
