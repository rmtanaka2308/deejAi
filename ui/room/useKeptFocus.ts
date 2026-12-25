import { useLayoutEffect, useRef, type FocusEvent } from 'react'
import type { QueuedSong } from './state'

/**
 * Finds a new place for the focus when the control that had it leaves the queue: a removed row, a closed editor
 * or an answered suggestion. Without this the focus would be lost, and the next Space would pause the music.
 * Spread the result on the section. Rows and editor carry the id of their song in `data-song`.
 */
export function useKeptFocus(queue: QueuedSong[]) {
  const ref = useRef<HTMLElement>(null)
  const focused = useRef<Element>(undefined)
  const before = useRef(queue)
  useLayoutEffect(() => {
    const last = before.current
    before.current = queue
    const gone = focused.current
    if (!gone || gone.isConnected) return
    focused.current = undefined
    const id = gone.closest('[data-song]')?.getAttribute('data-song')
    const place = (songs: QueuedSong[]) => songs.findIndex(s => s.id === id)
    // The row of the same song, or the one that took its place.
    const row = ref.current?.querySelectorAll<HTMLElement>('li[data-song]')[place(queue) < 0 ? Math.min(place(last), queue.length - 1) : place(queue)]
    // The same kind of control. The one that plays never takes the place of another, or the next Enter would change songs.
    const kind = ['[data-remove]', '[data-play]'].find(kind => gone.matches(kind)) ?? '[aria-expanded]'
    const next = id === undefined ? ref.current?.querySelector<HTMLElement>('select, li[data-song]')
      : gone.matches('li') ? row
      : row?.querySelector<HTMLElement>(kind) ?? row
    ;(next ?? ref.current?.querySelector<HTMLElement>('h2'))?.focus()
  })
  return {
    ref,
    onFocus(event: FocusEvent) { focused.current = event.target },
    // React stays silent when the element is removed, so this is always the person leaving.
    onBlur() { focused.current = undefined },
  }
}
