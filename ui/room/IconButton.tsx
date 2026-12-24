import { useEffect, useId, useLayoutEffect, useRef, useState, type ComponentProps } from 'react'
import { createPortal } from 'react-dom'
import type { LucideIcon } from 'lucide-react'
import { Action } from './Action'

/** How long the mouse rests on a button before its name shows up, in ms. Passing over it shows nothing. */
const rest = 250
/** From the button to its name and from the name to the edge of the window, in px. */
const gap = 7

// A click also gives the focus to a button, but only who arrives with the keys needs its name.
let byKeys = false
if (typeof window !== 'undefined') {
  addEventListener('keydown', () => { byKeys = true }, true)
  addEventListener('pointerdown', () => { byKeys = false }, true)
}

/** Takes away the name on the screen. There is only one at a time, also with the focus on a button and the mouse on another. */
let hideLast = () => {}

/** The name of a button, over everything else in the page and whole inside the window. It is drawn outside the list, which would cut it. */
function Tip({ of, text }: { of: HTMLElement, text: string }) {
  const tip = useRef<HTMLDivElement>(null)
  // The list may scroll and a notice may push the button away, so it looks at the button for as long as it is shown.
  useLayoutEffect(() => {
    let frame = 0
    function follow() {
      const { left, width, top, bottom } = of.getBoundingClientRect()
      const { offsetWidth, offsetHeight, style } = tip.current!
      const x = Math.max(gap, Math.min(left + (width - offsetWidth) / 2, document.documentElement.clientWidth - offsetWidth - gap))
      style.left = x + 'px'
      style.top = (bottom + gap + offsetHeight > innerHeight ? top - gap - offsetHeight : bottom + gap) + 'px'
      frame = requestAnimationFrame(follow)
    }
    follow()
    // With the focus on it, a button may leave the part of the list that is in sight.
    const sight = new IntersectionObserver(entries => { tip.current!.hidden = !entries.at(-1)!.isIntersecting })
    sight.observe(of)
    return () => {
      cancelAnimationFrame(frame)
      sight.disconnect()
    }
  }, [of])
  return createPortal(<div ref={tip} role="tooltip" className="tip">{text}</div>, of.closest('.room')!)
}

type Props = ComponentProps<typeof Action> & {
  icon: LucideIcon
  /** What a screen reader calls it. */
  name: string
  /** What shows up beside it, when the name says more than a person has to read. */
  tip?: string
}

/**
 * A button of the Sala with a picture and no written words. Its name shows up with the mouse and with the keys. While it
 * is blocked, the reason takes that place. `children` go over the picture.
 */
export function IconButton({ icon: Icon, name, tip = name, blocked, reasonId, className = '', children, ...props }: Props) {
  const reason = useId()
  const [over, setOver] = useState<HTMLElement>()
  const waiting = useRef<ReturnType<typeof setTimeout>>(undefined)
  function hide() {
    clearTimeout(waiting.current)
    setOver(undefined)
  }
  function show(button: HTMLElement) {
    hideLast()
    hideLast = hide
    setOver(button)
  }
  useEffect(() => () => clearTimeout(waiting.current), [])
  useLayoutEffect(() => {
    if (!over) return
    const press = (event: KeyboardEvent) => { if (event.key === 'Escape') hide() }
    addEventListener('keydown', press, true)
    return () => removeEventListener('keydown', press, true)
  }, [over])
  return <>
    <Action {...props} blocked={blocked} reasonId={reasonId ?? reason} aria-label={name} className={'icon ' + className}
      onPointerEnter={({ currentTarget }) => { waiting.current = setTimeout(() => show(currentTarget), rest) }}
      onPointerLeave={hide} onPointerDown={blocked ? undefined : hide}
      onFocus={({ currentTarget }) => { if (byKeys) show(currentTarget) }} onBlur={hide}>
      <Icon />{children}
    </Action>
    {blocked && !reasonId && <span id={reason} hidden>{blocked}</span>}
    {over && !props['aria-expanded'] && <Tip of={over} text={blocked ?? tip} />}
  </>
}
