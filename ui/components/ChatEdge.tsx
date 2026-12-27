import { useEffect, useRef, useState, type KeyboardEvent, type PointerEvent } from 'react'
import { least, most, sizeIn, type Area, type ChatPlace } from '../chat/layout'
import { holdPointer } from '../room/holdPointer'
import { Tooltip } from './Tooltip'
import './theme.css'

/** How far each arrow key moves the edge, in px. */
const step = 16

/**
 * The edge of the chat that changes its size, inside the element that has it. While the mouse holds it, only the style
 * changes, so nothing is drawn again by React. `onSize` hears the size at the end, or nothing for the usual one.
 */
export function ChatEdge({ place, area, size, onSize }: {
  place: ChatPlace, area: Area, size: number, onSize: (size?: number) => void
}) {
  const edge = useRef<HTMLDivElement>(null), holding = useRef<AbortController>(null)
  const [held, setHeld] = useState(false)
  const beside = place === 'side'
  useEffect(() => () => holding.current?.abort(), [place])

  function draw(size: number) {
    edge.current!.parentElement!.style[beside ? 'width' : 'minHeight'] = size + 'px'
    edge.current!.setAttribute('aria-valuenow', String(size))
  }
  function onPointerDown(event: PointerEvent) {
    if (event.button !== 0 || holding.current && !holding.current.signal.aborted) return
    const listening = holding.current = new AbortController()
    const at = (event: { clientX: number, clientY: number }) => beside ? event.clientX : event.clientY
    const start = at(event)
    let now = size
    function end(next: number) {
      listening.abort()
      setHeld(false)
      draw(next)
      if (next !== size) onSize(next)
    }
    holdPointer(event, listening, {
      move(event) {
        now = sizeIn(place, area, size + start - at(event))
        draw(now)
        setHeld(true)
      },
      drop: () => end(now),
      cancel: () => end(size),
    })
    addEventListener('keydown', event => {
      if (event.key !== 'Escape') return
      // Or it would also close the chat.
      event.preventDefault()
      event.stopPropagation()
      end(size)
    }, { capture: true, signal: listening.signal })
  }
  function onKeyDown(event: KeyboardEvent) {
    const wanted = {
      [beside ? 'ArrowLeft' : 'ArrowUp']: size + step, [beside ? 'ArrowRight' : 'ArrowDown']: size - step,
      Home: least[place], End: most(place, area),
    }[event.key]
    if (wanted === undefined && event.key !== 'Enter') return
    event.preventDefault()
    onSize(wanted && sizeIn(place, area, wanted))
  }
  return <Tooltip text="Arraste para mudar o tamanho · Dois cliques voltam ao padrão" side={beside ? 'left' : 'top'}>
    <div ref={edge} role="separator" tabIndex={0} aria-label="Tamanho do chat" aria-orientation={beside ? 'vertical' : 'horizontal'}
      aria-valuemin={least[place]} aria-valuemax={most(place, area)} aria-valuenow={size}
      onPointerDown={onPointerDown} onKeyDown={onKeyDown} onDoubleClick={() => onSize()}
      // What the person was writing keeps the focus, and no text is selected on the way.
      onMouseDown={event => event.preventDefault()}
      className={'absolute z-10 flex touch-none items-center justify-center before:rounded-sm before:[transition:background-color_var(--motion-fast)] '
        + 'hover:before:bg-primary focus-visible:before:bg-primary ' + (held ? 'before:bg-primary ' : 'before:bg-input ')
        + (beside ? 'inset-y-0 left-[calc(var(--space-md)/-2)] w-3 cursor-ew-resize before:h-[calc(var(--space-xl)*2)] before:w-1'
          : 'inset-x-0 top-[calc(var(--space-md)/-2)] h-3 cursor-ns-resize before:h-1 before:w-[calc(var(--space-xl)*2)]')}>
      {/* The mouse runs ahead of the edge, over things with a cursor and a color of their own. */}
      {held && <div className="fixed inset-0" />}
    </div>
  </Tooltip>
}
