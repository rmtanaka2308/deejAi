import { useState, type MouseEvent } from 'react'

/** How long the second half of a double click may take, in ms, and how far from the first one it may fall, in px. */
const wait = 500, reach = 10

/** What leaves with the answer, or moves what is around it. */
const moving = '.ghost button, .editor button:not([aria-pressed]), li [aria-expanded], [data-requeue], [data-undo], .mashup, .mix .primary, .job button'

/**
 * The card of a suggestion and the editor leave with the answer, and the list moves up under the pointer. The second half
 * of a double click would then remove a song or open its transition. Opening the editor moves the list down, and a song that goes back to
 * the queue takes its card away. The choice of a mashup takes the place of the list. Spread the result on what holds them all.
 */
export function useLateClick() {
  const [handlers] = useState(() => {
    let last: { x: number, y: number, at: number } | undefined
    return {
      onClickCapture(event: MouseEvent) {
        // The keys also click, without a count, and they go where the focus is.
        if (!event.detail) return
        const { clientX: x, clientY: y } = event, at = performance.now()
        if (last && at - last.at < wait && Math.hypot(x - last.x, y - last.y) <= reach) {
          event.preventDefault()
          event.stopPropagation()
        } else last = (event.target as Element).closest(moving) ? { x, y, at } : undefined
      },
    }
  })
  return handlers
}
