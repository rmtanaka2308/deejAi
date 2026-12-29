import { useEffect, useLayoutEffect, useRef, type FocusEvent } from 'react'
import { visibleQueue } from './rules'
import type { QueuedSong } from './state'

const isFocusLost = () => !document.activeElement || document.activeElement === document.body

/**
 * Finds a new place for the focus when the control that had it leaves the queue: a removed row, a closed editor,
 * an answered suggestion or a mashup that ended. Without this the focus would be lost, and the next Space would pause the music.
 * Spread the result on the section. Rows and editor carry the id of their song in `data-song`.
 */
export function useKeptFocus(queue: QueuedSong[]) {
  const ref = useRef<HTMLElement>(null)
  const focused = useRef<Element>(undefined)
  // The choices it was among, because only the one that had the focus may leave.
  const group = useRef<Element>(null)
  const blurred = useRef(false)
  const pending = useRef<{ gone: Element, last: QueuedSong[] }>(undefined)
  const latest = useRef(queue)
  const before = useRef(queue)

  function restore(gone: Element, last: QueuedSong[], now: QueuedSong[]) {
    // The work of a mashup ended, so another one can start.
    if (gone.closest('.job')) return ref.current?.querySelector<HTMLElement>('.mashup')?.focus()
    const id = gone.closest('[data-song]')?.getAttribute('data-song')
    const place = (songs: QueuedSong[]) => visibleQueue(songs).findIndex(s => s.id === id)
    // The row of the same song, or the one that took its place.
    const visibleNow = visibleQueue(now)
    const row = ref.current?.querySelectorAll<HTMLElement>('li[data-song]')[place(now) < 0 ? Math.min(place(last), visibleNow.length - 1) : place(now)]
    // The same kind of control. The one that plays never takes the place of another, or the next Enter would change songs.
    const kind = ['[data-remove]', '[data-play]'].find(kind => gone.matches(kind)) ?? '[aria-expanded]'
    const chosen = '[role="radio"][aria-checked="true"]'
    const next = group.current?.isConnected ? group.current.querySelector<HTMLElement>(chosen)
      : id === undefined ? ref.current?.querySelector<HTMLElement>(chosen + ', li[data-song]')
      : gone.matches('li') ? row
      : row?.querySelector<HTMLElement>(kind) ?? row
    ;(next ?? ref.current?.querySelector<HTMLElement>('h2'))?.focus()
  }

  useLayoutEffect(() => {
    const last = before.current
    before.current = latest.current = queue
    const gone = focused.current
    if (!gone || gone.isConnected) return
    focused.current = undefined
    // Do not steal focus while another window is active; restore it when this window comes back.
    if (blurred.current) {
      pending.current = { gone, last }
      return
    }
    // What came in its place may already have taken the focus, as the work of a mashup does.
    if (isFocusLost()) restore(gone, last, queue)
  })

  useEffect(() => {
    function onWindowFocus() {
      blurred.current = false
      const lost = pending.current
      pending.current = undefined
      if (lost && isFocusLost())
        restore(lost.gone, lost.last, latest.current)
    }
    addEventListener('focus', onWindowFocus)
    return () => removeEventListener('focus', onWindowFocus)
  }, [])

  return {
    ref,
    onFocus(event: FocusEvent) {
      focused.current = event.target
      group.current = event.target.closest('[role="radiogroup"]')
      blurred.current = false
      pending.current = undefined
    },
    // React stays silent when the element is removed, so this is either the person leaving or the window losing focus.
    onBlur(event: FocusEvent) {
      if (!event.relatedTarget && !document.hasFocus() && document.activeElement === event.target) {
        blurred.current = true
        return
      }
      focused.current = undefined
      blurred.current = false
      pending.current = undefined
    },
  }
}
