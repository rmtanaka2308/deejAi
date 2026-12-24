type Hold = { move: (event: PointerEvent) => void, drop: (event: PointerEvent) => void, cancel: () => void }

/**
 * Follows a pointer that was just pressed until it is let go, anywhere on the page. Other fingers, pens or mice are
 * ignored. It goes on until `listening` is aborted, which `drop` and `cancel` have to do.
 */
export function holdPointer(
  { pointerId }: { pointerId: number }, listening: AbortController, { move, drop, cancel }: Hold,
) {
  function on(type: 'pointermove' | 'pointerup' | 'pointercancel', then: (event: PointerEvent) => void) {
    // On the window, because the pointer may leave the element, and the element may leave the page for a moment.
    addEventListener(type, event => { if (event.pointerId === pointerId) then(event) }, listening)
  }
  // Without a button, it was let go where the page cannot see it: another window or a system menu.
  on('pointermove', event => event.buttons ? move(event) : cancel())
  on('pointerup', drop)
  on('pointercancel', cancel)
  addEventListener('blur', cancel, listening)
}
