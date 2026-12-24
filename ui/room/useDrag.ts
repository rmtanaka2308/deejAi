import { useEffect, useLayoutEffect, useRef, useState, type PointerEvent, type RefObject } from 'react'
import { holdPointer } from './holdPointer'
import type { QueuedSong } from './state'

/** Pressing for this long, in ms, takes the song without moving. A click is faster. */
const still = 300

/** What the pointer holds, from the moment it presses a row. */
type Hand = {
  song: QueuedSong
  /** Where the row was on the screen, and its size. */
  left: number, top: number, width: number, height: number
  /** Where the row was in the list, in case it leaves the queue. */
  home: number
  /** Where the pointer is, and how far it went. */
  x: number, y: number, right: number, down: number
  /** Before this it may be only a click, or a finger scrolling the list. */
  taken: boolean
  /** Letting go here changes nothing. */
  refused: boolean
  stop: () => void
  land: (key: 'Enter' | 'Escape') => void
}
/** A song drawn over the page. Its row stays in the list as an empty space. `landing` after it is let go. */
export type Held = Pick<Hand, 'song' | 'width' | 'height' | 'home' | 'left' | 'refused'> & { key: number, landing: boolean }

type Moves = {
  /** A row was pressed. Any other move ends. */
  start: () => void
  /** Whether the song can still leave its place. */
  free: (song: QueuedSong) => boolean
  /** Opens the space in a place counted among the other songs, and answers if it can. Otherwise, opens it at the origin. */
  open: (song: QueuedSong, place?: number) => boolean
  /** Leaves the song in the open space, or gives up. */
  end: (key: 'Enter' | 'Escape') => void
}

/** Takes a song by its row and carries it anywhere on the screen. `float` is what is drawn over the page. */
export function useDrag(list: RefObject<HTMLElement | null>, { start, free, open, end }: Moves) {
  const [held, setHeld] = useState<Held>()
  const float = useRef<HTMLDivElement>(null)
  const hand = useRef<Hand>(undefined)
  const rowOf = ({ id }: QueuedSong) => list.current!.querySelector<HTMLElement>(`[data-song="${CSS.escape(id)}"]`)

  const put = (x: number, y: number) => { if (float.current) float.current.style.transform = `translate(${x}px, ${y}px)` }
  function carry() {
    const now = hand.current
    if (now?.taken) put(now.left + now.right, now.top + now.down)
  }
  useLayoutEffect(() => {
    if (!held?.landing) return carry()
    // Over the empty space, which may be out of sight if the list scrolled. A song that left the queue has none.
    const { clientHeight, scrollTop } = list.current!
    const { offsetTop, offsetHeight } = rowOf(held.song) ?? { offsetTop: held.home, offsetHeight: held.height }
    const scroll = Math.max(offsetTop + offsetHeight - clientHeight, Math.min(offsetTop, scrollTop))
    if (scroll !== scrollTop) list.current!.scrollTop = scroll
    put(held.left, list.current!.getBoundingClientRect().top + offsetTop - list.current!.scrollTop)
  })
  useEffect(() => {
    if (!held?.landing) return
    let gone = false
    void (async () => {
      // The space may move while the song slides to it. With less motion, there is nothing to wait for.
      for (;;) {
        const running = float.current?.getAnimations() ?? []
        if (!running.length || gone) break
        await Promise.allSettled(running.map(animation => animation.finished))
      }
      // Another song may already be in the hand.
      if (!gone) setHeld(now => now === held ? undefined : now)
    })()
    return () => { gone = true }
  }, [held])

  /** Where the songs that played start on the screen, right below the queue. Nothing can be left from there on. */
  const queueEnd = () => list.current!.querySelector('.past')?.getBoundingClientRect().top ?? Infinity
  /** From the top of the list to the end of the section or of the queue, so the margins around the rows also count. */
  function over({ x, y }: Hand) {
    const { left, right, bottom } = list.current!.closest('section')!.getBoundingClientRect()
    return x >= left && x < right && y >= list.current!.getBoundingClientRect().top && y < Math.min(bottom, queueEnd())
  }

  /** Finds where the song would enter. It takes the place of another when it covers half of it. */
  function follow() {
    const now = hand.current, row = now?.taken && rowOf(now.song)
    if (!row) return
    carry()
    const y = now.top + now.down - list.current!.getBoundingClientRect().top + list.current!.scrollTop
    const place = [...list.current!.querySelectorAll<HTMLElement>('[data-song]')].filter(other => {
      const { offsetTop, offsetHeight } = other
      return other !== row && offsetTop + offsetHeight / 2 < (offsetTop < row.offsetTop ? y : y + now.height)
    }).length
    const refused = !open(now.song, over(now) ? place : undefined)
    if (refused === now.refused) return
    now.refused = refused
    setHeld(held => held && { ...held, refused })
  }

  function press(event: PointerEvent, song: QueuedSong) {
    // One pointer at a time.
    if (hand.current || event.button !== 0 || (event.target as Element).closest('button')) return
    const row = event.currentTarget as HTMLElement, { clientX: x, clientY: y, pointerType, timeStamp: key } = event
    const { left, top, width, height } = row.getBoundingClientRect(), home = row.offsetTop
    start()
    const listening = new AbortController()
    const waiting = setTimeout(take, still)
    // The list scrolls by itself while the song waits near its edge.
    const scrolling = setInterval(() => {
      if (!now.taken || !over(now)) return
      const { top, bottom } = list.current!.getBoundingClientRect(), edge = (bottom - top) / 8
      const speed = now.y < top + edge ? -1 : now.y > bottom - edge ? 1 : 0
      // The end of the queue stops half a row below the pointer, so the song can still be left there.
      const left = Math.max(0, queueEnd() - now.y - now.height / 2)
      if (speed) list.current!.scrollTop += Math.min(speed * edge / 4, left)
    }, 40)
    const now: Hand = hand.current = {
      song, left, top, width, height, home, x, y, right: 0, down: 0, taken: false, refused: false,
      stop() {
        clearTimeout(waiting)
        clearInterval(scrolling)
        listening.abort()
        hand.current = undefined
      },
      land(key) {
        now.stop()
        if (!now.taken) return
        end(key)
        setHeld(held => held && { ...held, landing: true })
      },
    }
    function take() {
      clearTimeout(waiting)
      if (!free(song)) return now.stop()
      now.taken = true
      open(song)
      setHeld({ key, song, left, width, height, home, refused: false, landing: false })
    }
    holdPointer(event, listening, {
      move({ clientX, clientY }) {
        Object.assign(now, { x: clientX, y: clientY, right: clientX - x, down: clientY - y })
        const far = Math.hypot(now.right, now.down)
        // A finger or a pen that moves at once is scrolling the list.
        if (!now.taken && pointerType !== 'mouse') return far > 10 ? now.stop() : undefined
        if (!now.taken && far >= 4) take()
        follow()
      },
      drop() { now.land(now.refused ? 'Escape' : 'Enter') },
      cancel() { now.land('Escape') },
    })
    list.current!.addEventListener('scroll', follow, listening)
    addEventListener('keydown', event => {
      if (event.key !== 'Escape' || !now.taken) return
      event.preventDefault()
      now.land('Escape')
    }, listening)
  }

  useEffect(() => () => hand.current?.stop(), [])
  useEffect(() => {
    // Without this the browser takes the finger back to scroll the page. React cannot do it, because it only listens.
    const area = list.current!, stay = (event: TouchEvent) => { if (hand.current?.taken) event.preventDefault() }
    area.addEventListener('touchmove', stay, { passive: false })
    return () => area.removeEventListener('touchmove', stay)
  }, [])

  return { held, float, press, follow, busy: () => !!hand.current, cancel: () => hand.current?.land('Escape') }
}
