import { Volume2, VolumeX } from 'lucide-react'
import { useEffect, useRef, useState, type CSSProperties, type KeyboardEvent, type PointerEvent } from 'react'
import { IconButton } from './IconButton'
import { volumeAt, volumePlace } from './rules'
import type { RoomAction, RoomState } from './state'

/** How long it stays open after the mouse leaves, in ms, because in a narrow window the slider is a little away from the icon. */
const linger = 300

/** Where the middle of the handle is, which does not reach the ends of the line. */
const handleAt = (place: number): CSSProperties['left'] =>
  `calc(var(--space-md) / 2 + (100% - var(--space-md)) * ${place / 100})`

/** The volume of the app: only an icon, until the mouse or the focus comes to it. */
export function Volume({ output: { volumeDb, muted }, act }: {
  output: NonNullable<RoomState['output']>, act: (action: RoomAction) => void
}) {
  // The focus is followed here and not by the styles, because a window behind the others has no :focus.
  const [focused, setFocused] = useState(false)
  const [over, setOver] = useState(false)
  const leaving = useRef<ReturnType<typeof setTimeout>>(undefined)
  useEffect(() => () => clearTimeout(leaving.current), [])

  const saved = volumePlace(volumeDb), place = muted ? 0 : saved
  const Icon = muted ? VolumeX : Volume2
  const name = muted ? `Tirar do mudo (volta para ${saved}%)` : 'Silenciar'
  const toggle = () => act({ type: 'setOutputVolume', volumeDb, muted: !muted })
  function onKeyDown(event: KeyboardEvent) {
    if (event.key.toLowerCase() !== 'm' || event.repeat || event.ctrlKey || event.altKey || event.metaKey) return
    event.preventDefault()
    toggle()
  }
  function point(event: PointerEvent, inside: boolean) {
    if (event.pointerType === 'touch') return
    clearTimeout(leaving.current)
    if (inside) setOver(true)
    else leaving.current = setTimeout(() => setOver(false), linger)
  }

  return <>
    <span className="edge" aria-hidden="true" />
    <div className={['volume', (focused || over) && 'opened', muted && 'muted'].filter(Boolean).join(' ')} onKeyDown={onKeyDown}
      onPointerEnter={event => point(event, true)} onPointerLeave={event => point(event, false)}
      onFocus={() => setFocused(true)}
      onBlur={event => { if (!event.currentTarget.contains(event.relatedTarget)) setFocused(false) }}>
      <IconButton name={name} icon={Icon} data-tip-above onClick={toggle} />
      <div className="level">
        <Icon aria-hidden="true" />
        <span className="track">
          <i className="fill" style={{ width: handleAt(place) }} />
          {muted && <i className="mark" style={{ left: handleAt(saved) }} />}
          <input type="range" min={0} max={100} step={5} value={place} aria-label="Volume"
            aria-valuetext={muted ? `Mudo (volta para ${saved}%)` : saved + '%'}
            onChange={event => act({ type: 'setOutputVolume', volumeDb: volumeAt(Number(event.currentTarget.value)), muted: false })} />
        </span>
        {/* Opening moves the icon to the left, and this comes under a mouse that was about to click on it. */}
        <span className="number" aria-hidden="true" data-tip={name} data-tip-above onClick={toggle}>{place}%</span>
      </div>
    </div>
  </>
}
