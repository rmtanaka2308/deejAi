import { AudioLines, Layers, Mic, Trash2, X } from 'lucide-react'
import { useEffect, useId, useLayoutEffect, useRef, useState } from 'react'
import { Action } from './Action'
import type { Bridge, QueuedSong, RoomAction } from './state'

export type BridgeEntry = QueuedSong & { bridge: Bridge }

/**
 * Compact link between two neighboring songs joined by a mashup bridge (#554).
 * Closed, nothing inside the detail is in the tab order or read by screen readers.
 */
export function BridgeLink({ bridge, nextSongId, editing, compact, act }: {
  bridge: BridgeEntry
  /** Next song after the bridge, when the detail can also open the transition editor (e.g. in "A seguir"). */
  nextSongId?: string
  editing?: boolean
  /** Inside the player ("A seguir"), where it shows the word "Mashup" beside the icon. */
  compact?: boolean
  act: (action: RoomAction) => void
}) {
  const [open, setOpen] = useState(false)
  const box = useRef<HTMLDivElement>(null)
  const opener = useRef<HTMLButtonElement>(null)
  const detail = useRef<HTMLDivElement>(null)
  const heading = useId()
  const { voice, base } = bridge.bridge
  const readingPercent = !bridge.ready && bridge.reading?.progress !== undefined
    ? Math.round(bridge.reading.progress * 100)
    : undefined
  const stateWord = bridge.ready ? 'pronto' : 'preparando'
  const statusText = readingPercent !== undefined ? `${stateWord} · ${readingPercent}%` : stateWord
  const stateTitle = bridge.ready ? 'Pronto' : readingPercent !== undefined ? `Preparando · ${readingPercent}%` : 'Preparando'
  const label = `Mashup ${stateWord} entre ${voice} e ${base}${readingPercent !== undefined ? ` · ${readingPercent}%` : ''}`
  const baseTip = `Mashup ${stateWord}: voz de ${voice} sobre a base de ${base}${readingPercent !== undefined ? ` · ${readingPercent}%` : ''}`
  const tip = bridge.blocked ? `${baseTip}. ${bridge.blocked}` : baseTip

  useEffect(() => {
    if (!open) return
    const press = (event: PointerEvent) => { if (!box.current?.contains(event.target as Node)) setOpen(false) }
    addEventListener('pointerdown', press)
    return () => removeEventListener('pointerdown', press)
  }, [open])

  useLayoutEffect(() => {
    if (open) detail.current?.scrollIntoView({ block: 'nearest' })
  }, [open])

  function close(focusTrigger = false) {
    setOpen(false)
    if (focusTrigger) opener.current?.focus()
  }

  return <div ref={box} className={compact ? 'bridge-control compact' : 'bridge-control'}
    onKeyDown={event => {
      if (!open || event.key !== 'Escape') return
      event.preventDefault()
      event.stopPropagation()
      close(true)
    }}
    onBlur={event => {
      if (open && event.relatedTarget && !event.currentTarget.contains(event.relatedTarget)) setOpen(false)
    }}>
    <div className={compact ? 'bridge-chip compact' : 'bridge-chip'}>
      <button ref={opener} type="button" className={compact ? 'bridge-pill' : 'bridge-icon'}
        aria-label={label} aria-expanded={open} data-tip={tip} onClick={() => setOpen(was => !was)}>
        <Layers aria-hidden="true" /><span>Mashup · {statusText}</span>
      </button>
      <Action className="bridge-unlink" blocked={bridge.blocked}
        aria-label={`Tirar mashup entre ${voice} e ${base}`}
        data-tip={bridge.blocked ? `Tirar mashup. ${bridge.blocked}` : 'Tirar mashup e separar as músicas'}
        onClick={() => {
          close()
          act({ type: 'removeSong', songId: bridge.id })
        }}><X aria-hidden="true" /></Action>
    </div>
    {open && <div ref={detail} className="panel bridge-detail" role="region" aria-labelledby={heading}>
      <span id={heading} className="spoken">{label}</span>
      <div className="bridge-parts">
        <span className="bridge-state">{stateTitle}</span>
        <span className="part"><Mic aria-hidden="true" /><span>Voz: <strong>{voice}</strong></span></span>
        <span className="part"><AudioLines aria-hidden="true" /><span>Base: <strong>{base}</strong></span></span>
      </div>
      <div className="bridge-actions">
        {nextSongId && <Action blocked={bridge.blocked} onClick={() => {
          close()
          act(editing ? { type: 'cancelTransition' } : { type: 'editTransition', songId: nextSongId })
        }}>{editing ? 'Fechar edição' : 'Mudar transição'}</Action>}
        <Action className="remove-mashup" blocked={bridge.blocked} onClick={() => {
          close()
          act({ type: 'removeSong', songId: bridge.id })
        }}><Trash2 aria-hidden="true" />Tirar mashup</Action>
      </div>
    </div>}
  </div>
}
