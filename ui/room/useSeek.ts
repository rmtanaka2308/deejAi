import { useEffect, useRef, useState, type KeyboardEvent, type PointerEvent } from 'react'
import { lastPoint, seekKey } from './rules'
import type { Playback, RoomAction } from './state'
import { longTime } from './texts'

type Point = { songId: string, seconds: number }

/**
 * Choosing a point of the song, by dragging along a bar or with the keys. It knows nothing about the look of the bar:
 * spread `bar` on what is as wide as the song, and draw `point` of `end` seconds in it.
 */
export function useSeek(playback: Playback | undefined, waits: boolean, act: (action: RoomAction) => void) {
  /** The point under the pointer. The sound only goes there when the person lets go. */
  const [chosen, setChosen] = useState<Point>()
  /** What a screen reader was told. It stays while the bar has the focus, or it would be read again at each second. */
  const [told, setTold] = useState<Point>()
  const stopDrag = useRef<() => void>(undefined)
  const mix = playback?.mix
  const songId = playback ? playback.song.id + (mix?.to.id ?? '') : ''
  const [now, end] = mix ? [mix.elapsed, mix.total] : [playback?.position ?? 0, playback?.song.seconds]
  const point = chosen?.songId === songId && !waits ? chosen.seconds : now
  const last = lastPoint(end ?? 0)
  if (told && told.songId !== songId) setTold({ songId, seconds: now })

  const latest = useRef({ songId, waits, act })
  useEffect(() => { latest.current = { songId, waits, act } })
  useEffect(() => () => stopDrag.current?.(), [])

  /** Another song, or a change of songs, may have started since the person pressed the bar. */
  function go(to: Point) {
    const { songId, waits, act } = latest.current
    if (waits || to.songId !== songId) return
    setTold(told => told && to)
    act({ type: 'seek', ...to })
  }

  function onPointerDown(event: PointerEvent) {
    if (event.button !== 0 || waits || !end) return
    stopDrag.current?.()
    const bar = event.currentTarget
    const under = ({ clientX }: { clientX: number }): Point => {
      const { left, width } = bar.getBoundingClientRect()
      return { songId, seconds: Math.min(last, Math.max(0, (clientX - left) / width * end)) }
    }
    const listening = new AbortController()
    const stop = stopDrag.current = () => {
      listening.abort()
      stopDrag.current = undefined
      setChosen(undefined)
    }
    setChosen(under(event))
    // On the window, because the pointer may leave the bar.
    // Without a button, it was let go where the page cannot see it: another window or a system menu.
    addEventListener('pointermove', event => event.buttons ? setChosen(under(event)) : stop(), listening)
    addEventListener('pointerup', event => { stop(); go(under(event)) }, listening)
    addEventListener('pointercancel', stop, listening)
    addEventListener('keydown', event => {
      if (event.key !== 'Escape') return
      event.preventDefault()
      stop()
    }, listening)
  }

  return {
    point, end,
    bar: end ? {
      role: 'slider', tabIndex: 0, 'aria-label': 'Ponto da música', 'aria-disabled': waits || undefined,
      'aria-valuemin': 0, 'aria-valuemax': Math.floor(last),
      'aria-valuenow': Math.floor(Math.min(last, told?.seconds ?? point)),
      'aria-valuetext': `${longTime(told?.seconds ?? point)} de ${longTime(end)}`,
      onPointerDown,
      onKeyDown(event: KeyboardEvent) {
        const seconds = seekKey(event, point, last)
        if (seconds === undefined) return
        event.preventDefault()
        go({ songId, seconds })
      },
      onFocus: () => setTold({ songId, seconds: point }),
      onBlur: () => setTold(undefined),
    } : undefined,
  }
}
