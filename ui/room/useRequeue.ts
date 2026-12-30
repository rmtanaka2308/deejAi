import { useEffect, useLayoutEffect, useRef, useState, type PointerEvent, type RefObject } from 'react'
import { firstFree, isRefusal, splitsBridge, visibleQueue } from './rules'
import type { Notice, PlayedSong, QueuedSong, RoomAction } from './state'
import { useDrag } from './useDrag'

/** The space where a song would enter: a place counted among the queue, or its end, which the app may order. */
type Spot = { songId: string, place: number, sent?: boolean }
const end = Infinity

type Sala = {
  /** The queue in the order of the screen, and as the engine knows it. */
  queue: QueuedSong[], known: QueuedSong[]
  played?: PlayedSong[]
  notices: Notice[]
  /** The song right before the first of the queue. */
  current?: string
  act: (action: RoomAction) => void, say: (text: string) => void
}

/** Puts a song that played back in the queue, with the button of its card or by dragging the card (ADR 0014). */
export function useRequeue(list: RefObject<HTMLElement | null>, sala: Sala) {
  const { known, played, notices, say } = sala
  const [spot, setSpot] = useState<Spot>()
  const latest = useRef({ ...sala, spot })
  useLayoutEffect(() => { latest.current = { ...sala, spot } })
  /** The songs that were asked for and have no answer yet, with their names. */
  const waiting = useRef(new Map<string, string>())
  const heard = useRef(notices)
  /** What had the focus before the pointer took a card. */
  const focused = useRef<Element>(null)

  // Known at once, because a quick drag can end before React draws its last step.
  function change(next?: Spot) {
    latest.current.spot = next
    setSpot(next)
  }
  function ask(songId: string, afterId?: string) {
    const { played, act } = latest.current
    const song = played?.find(({ id }) => id === songId)
    // A second click would only be refused.
    if (!song || waiting.current.has(songId)) return
    waiting.current.set(songId, song.name)
    act({ type: 'requeueSong', songId, ...afterId !== undefined && { afterId } })
  }

  const drag = useDrag<PlayedSong>(list, {
    start() { change() },
    free: ({ id }) => !!latest.current.played?.some(s => s.id === id && !s.blocked) && !waiting.current.has(id),
    open({ id }, place, late) {
      const { queue, spot } = latest.current
      const visible = visibleQueue(queue)
      const splits = place !== undefined && place !== end && splitsBridge(queue, place)
      const can = place !== undefined && place >= firstFree(queue, id) && !splits
      const next = !can ? undefined : { songId: id, place: visible.length ? place : end }
      if (next?.place !== spot?.place) change(next)
      return can || (splits ? 'Não dá para colocar uma música no meio de um mashup.'
        : late || place !== undefined ? 'Aqui a música já está tocando ou vai começar. Solte mais abaixo.'
        : 'Solte na fila, acima da linha.')
    },
    end(key) {
      const { spot, queue, current } = latest.current
      if (key === 'Enter' && spot) {
        change({ ...spot, sent: true })
        const visible = visibleQueue(queue)
        const first = queue[0]?.bridge && queue[0].blocked ? queue[0].id : current
        return ask(spot.songId, spot.place === end ? undefined : visible[spot.place - 1]?.id ?? first)
      }
      change()
      // The press took it, because a card has no focus of its own.
      if (document.activeElement === document.body && focused.current instanceof HTMLElement)
        focused.current.focus({ preventScroll: true })
    },
  }, true)

  // The songs may have changed places under a pointer that is still, or the card may be gone.
  useEffect(() => {
    const { song, landing } = drag.held ?? {}
    if (song && !landing && !played?.some(({ id }) => id === song.id)) drag.cancel()
    else drag.follow()
  }, [known, played])
  useEffect(() => {
    if (!spot?.sent) return
    // The row takes the space as soon as the engine answers. Without an answer, nothing stays open.
    const timer = setTimeout(() => change(), 1000)
    return () => clearTimeout(timer)
  }, [spot])

  useLayoutEffect(() => {
    const last = heard.current
    heard.current = notices
    const refused = notices.some(notice => isRefusal(notice) && !last.some(({ id }) => id === notice.id))
    for (const [id, name] of waiting.current) {
      if (played?.some(song => song.id === id)) {
        if (!refused) continue
        waiting.current.delete(id)
        change()
        // The reason is a notice, which is already read aloud.
        list.current!.querySelector<HTMLElement>(`[data-requeue="${CSS.escape(id)}"]`)?.focus({ preventScroll: true })
        continue
      }
      waiting.current.delete(id)
      const visible = visibleQueue(known)
      const place = visible.findIndex(({ replacesId }) => replacesId === id)
      const row = place < 0 ? undefined : list.current!.querySelector<HTMLElement>(`[data-song="${CSS.escape(visible[place].id)}"]`)
      ;(row ?? list.current!.closest('section')!.querySelector<HTMLElement>('h2'))?.focus({ preventScroll: true })
      row?.scrollIntoView({ block: 'nearest' })
      say(`Coloquei ${name} na fila de novo${row ? `, na posição ${place + 1} de ${visible.length}` : ''}.`)
    }
  }, [known, played, notices])

  /** Always the same functions, or every card would be drawn again with each change of the queue. */
  const [handlers] = useState(() => ({
    press(event: PointerEvent, song: PlayedSong) {
      focused.current = document.activeElement
      drag.press(event, song)
    },
    requeue: (songId: string) => ask(songId),
  }))

  // The card leaves in the same step in which the new row arrives, so the space goes with it.
  const open = spot && played?.some(({ id }) => id === spot.songId) ? spot : undefined
  return {
    ...handlers, held: drag.held, float: drag.float,
    space: open && { index: Math.min(open.place, visibleQueue(sala.queue).length), end: open.place === end, height: drag.held?.height },
  }
}
