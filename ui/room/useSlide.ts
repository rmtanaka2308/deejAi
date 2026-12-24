import { useLayoutEffect, useRef, type RefObject } from 'react'

const id = (row: Element) => row.getAttribute('data-song')!
const rowsOf = (list: HTMLElement) => [...list.querySelectorAll<HTMLElement>('[data-song]')]

/** How far a row is drawn from its place, also in the middle of an animation. */
const shift = (row: Element) => new DOMMatrix(getComputedStyle(row).transform).m42

/**
 * When the order of a list changes, each row slides to its new place. The rows carry the id of their song in
 * `data-song`, the list is what they are placed in (`position: relative`), and room.css says how long it takes.
 * Only `transform` changes, so the page is laid out once for each new order.
 */
export function useSlide(list: RefObject<HTMLElement | null>, held: (row: HTMLElement) => boolean) {
  const before = useRef(new Map<string, number>())
  useLayoutEffect(() => {
    if (!list.current) return
    const { scrollTop, clientHeight } = list.current
    const last = before.current
    const rows = rowsOf(list.current)
    before.current = new Map(rows.map(row => [id(row), row.offsetTop]))
    if ([...last.keys()].join() === [...before.current.keys()].join()) return

    const seen = (top: number, { offsetHeight }: HTMLElement) =>
      top + offsetHeight > scrollTop && top < scrollTop + clientHeight
    const moved = rows.flatMap(row => {
      const from = last.get(id(row)), to = row.offsetTop
      // Nobody sees the ones far away, and there may be 100.
      if (from === undefined || held(row) || !seen(from, row) && !seen(to, row)) return []
      const by = from + shift(row) - to
      return by ? [{ row, by }] : []
    })
    for (const { row, by } of moved) {
      row.style.transition = 'none'
      row.style.transform = `translateY(${by}px)`
    }
    // Makes the browser notice where each row starts. Without this it would only see where it ends.
    void list.current.offsetTop
    for (const { row } of moved) row.style.transition = row.style.transform = ''
  })
}
