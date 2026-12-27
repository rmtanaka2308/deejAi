import { useRef, type CSSProperties, type KeyboardEvent, type ReactNode } from 'react'

type Option<T> = {
  value: T, name: string
  /** What it does, for who hears the screen, and the same with its name, for the tip. */
  help?: string, tip?: string
  /** Why it cannot be chosen now. */
  blocked?: string
  style?: CSSProperties, children: ReactNode
}

/**
 * One choice among a few buttons. Tab reaches the chosen one, and the arrows go through the others and choose them.
 * They reach a blocked one too, which says why, but it is not chosen.
 */
export function Radios<T extends string | number>({ label, className, value, options, describedBy, pick }: {
  label: string, className: string, value: T, options: Option<T>[], describedBy?: string, pick: (value: T) => void
}) {
  const group = useRef<HTMLDivElement>(null)
  // Choosing again what is chosen changes nothing.
  const choose = ({ value: next, blocked }: Option<T>) => { if (!blocked && next !== value) pick(next) }
  function onKeyDown(event: KeyboardEvent) {
    const step = { ArrowRight: 1, ArrowDown: 1, ArrowLeft: -1, ArrowUp: -1 }[event.key]
    if (!step || event.ctrlKey || event.altKey || event.metaKey) return
    event.preventDefault()
    const buttons = [...group.current!.querySelectorAll('button')]
    const next = (buttons.indexOf(event.target as HTMLButtonElement) + step + buttons.length) % buttons.length
    buttons[next].focus()
    choose(options[next])
  }
  return <div ref={group} role="radiogroup" className={className} aria-label={label} aria-describedby={describedBy} onKeyDown={onKeyDown}>
    {options.map(option => {
      const { value: own, name, help, tip, blocked, style, children } = option
      return <button key={own} type="button" role="radio"
        aria-label={name} aria-description={blocked ?? help} data-tip={tip} style={style}
        aria-checked={own === value} aria-disabled={blocked ? true : undefined} tabIndex={own === value ? 0 : -1}
        onClick={() => choose(option)}>{children}</button>
    })}
  </div>
}
