import { useEffect, useRef } from 'react'

/** How long the mouse rests on something before its name shows up, in ms. Only passing by shows nothing. */
const rest = 250
/** From the button to its name and from the name to the edges of the window, in px. */
const gap = 6
/** The name of something in a `data-tip-outside` opens under all of it, unless that is farther than this, in px. */
const far = 100

/**
 * Shows the `data-tip` of what is under the mouse, or of where the keys arrive: the name of a button that has only a
 * picture, or why something cannot happen now. There is one for the whole Sala, drawn over everything, because the
 * list would cut it and the window has edges. It changes the page by hand, so showing a name draws no row again.
 */
export function Tip() {
  const tip = useRef<HTMLDivElement>(null)
  useEffect(() => {
    const box = tip.current!, room = box.closest<HTMLElement>('.room')!, listening = new AbortController()
    let of: HTMLElement | undefined, waiting: ReturnType<typeof setTimeout> | undefined, frame = 0
    // A click also gives the focus to a button, but only who arrives with the keys needs its name.
    let byKeys = false
    // A button may leave the part of the list that is in sight.
    let inSight = true
    const sight = new IntersectionObserver(entries => { inSight = entries.at(-1)!.isIntersecting })

    function hide() {
      cancelAnimationFrame(frame)
      sight.disconnect()
      of = undefined
      box.hidden = true
    }
    function show(next: HTMLElement) {
      hide()
      of = next
      inSight = true
      sight.observe(next)
      follow()
    }
    // The list may scroll, a notice may push the button away and its name may change, so it looks at it all the time.
    function follow() {
      if (!of?.isConnected) return hide()
      const text = of.dataset.tip
      box.hidden = !text || !inSight || of.ariaExpanded === 'true'
      if (!box.hidden) {
        if (box.textContent !== text) box.textContent = text!
        const { left, width, top, bottom } = of.getBoundingClientRect(), { offsetWidth, offsetHeight, style } = box
        const x = Math.min(left + (width - offsetWidth) / 2, document.documentElement.clientWidth - offsetWidth - gap)
        style.left = Math.max(gap, x) + 'px'
        const over = (at: { top: number }) => at.top - gap - offsetHeight, under = (at: { bottom: number }) => at.bottom + gap
        const own = { top, bottom }, around = of.closest('[data-tip-outside]')?.getBoundingClientRect() ?? own
        // Below the volume is the slider that it opened, in a narrow window.
        const places = 'tipAbove' in of.dataset ? [over(own), under(own)]
          // Out of the editor, or it would hide what the person compares. By its button when a low window has no room there.
          : [...around.bottom - bottom > far ? [] : [under(around)], over(around), under(own), over(own)]
        style.top = (places.find(place => place >= 0 && place + offsetHeight <= innerHeight) ?? gap) + 'px'
      }
      frame = requestAnimationFrame(follow)
    }

    // The bar of the song only has a tip while it waits, and that may start with the mouse already on it.
    const tipped = (at: EventTarget | null) => at instanceof Element ? at.closest<HTMLElement>('[data-tip], [role="slider"]') : null
    const listen = <K extends keyof HTMLElementEventMap>(type: K, on: (event: HTMLElementEventMap[K]) => void) =>
      room.addEventListener(type, on, listening)
    listen('pointerover', event => {
      const next = tipped(event.target)
      if (!next || next === tipped(event.relatedTarget)) return
      clearTimeout(waiting)
      waiting = setTimeout(() => show(next), rest)
    })
    listen('pointerout', event => {
      const last = tipped(event.target)
      if (!last || last === tipped(event.relatedTarget)) return
      clearTimeout(waiting)
      if (of === last) hide()
    })
    listen('pointerdown', event => {
      const pressed = tipped(event.target)
      // What cannot be pressed goes on saying why.
      if (!pressed || pressed.ariaDisabled === 'true') return
      clearTimeout(waiting)
      if (of === pressed) hide()
    })
    listen('focusin', event => {
      if (byKeys && event.target === tipped(event.target)) show(event.target as HTMLElement)
    })
    listen('focusout', event => { if (of === event.target) hide() })
    const everywhere = { capture: true, signal: listening.signal }
    addEventListener('pointerdown', () => { byKeys = false }, everywhere)
    addEventListener('keydown', event => {
      byKeys = true
      if (event.key === 'Escape') hide()
    }, everywhere)
    return () => {
      listening.abort()
      clearTimeout(waiting)
      hide()
    }
  }, [])
  return <div ref={tip} role="tooltip" className="tip" hidden />
}
