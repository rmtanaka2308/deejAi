import { Headphones, Square, Volume2, VolumeX, X } from 'lucide-react'
import { useEffect, useId, useRef, useState, type KeyboardEvent } from 'react'
import { NativeSelect } from '../components/NativeSelect'
import {
  canReachLocalAudio,
  fetchAudioState,
  stopCue,
  updateAudioConfig,
  type AudioConfigPatch,
  type AudioOutputsState,
  type CueIdleMode,
} from './audioCue'
import { Radios } from './Radios'
import { clock } from './texts'

type Props = {
  state: AudioOutputsState | null
  onStateChange: (next: AudioOutputsState | null) => void
  onClose: () => void
  /** Optional custom fetch implementation for unit tests. */
  fetchImpl?: typeof fetch
}

const idleOptions: { value: CueIdleMode, name: string, detail: string }[] = [
  { value: 'mirror', name: 'Tocar a mesma música da pista', detail: 'O fone acompanha o som principal.' },
  { value: 'silent', name: 'Ficar em silêncio', detail: 'O fone só toca quando você pedir uma prévia.' },
]

/**
 * Dialog for configuring the main floor output and independent headphone (Cue) output.
 * Supports device selection, cue volume, idle headphone behavior, and live preview status/stop.
 */
export function AudioOutputs({ state, onStateChange, onClose, fetchImpl }: Props) {
  const [loading, setLoading] = useState(state === null)
  const [busy, setBusy] = useState(false)
  const [error, setError] = useState<string | null>(null)

  const mainSelectRef = useRef<HTMLSelectElement>(null)
  const closeButtonRef = useRef<HTMLButtonElement>(null)
  const onCloseRef = useRef(onClose)
  onCloseRef.current = onClose
  const onStateChangeRef = useRef(onStateChange)
  onStateChangeRef.current = onStateChange

  const titleId = useId()
  const noteId = useId()
  const mainId = useId()
  const cueId = useId()
  const volId = useId()

  useEffect(() => {
    const previousFocus = typeof document !== 'undefined' ? (document.activeElement as HTMLElement | null) : null
    if (mainSelectRef.current) mainSelectRef.current.focus?.()
    else closeButtonRef.current?.focus?.()
    return () => {
      if (previousFocus && typeof previousFocus.focus === 'function') {
        previousFocus.focus()
      }
    }
  }, [])

  useEffect(() => {
    if (typeof addEventListener !== 'function') return
    function onKeyDown(event: globalThis.KeyboardEvent) {
      if (event.key !== 'Escape') return
      event.preventDefault()
      event.stopPropagation()
      onCloseRef.current()
    }
    addEventListener('keydown', onKeyDown)
    return () => removeEventListener('keydown', onKeyDown)
  }, [])

  async function refresh(signal?: AbortSignal) {
    if (!fetchImpl && !canReachLocalAudio()) {
      setLoading(false)
      return
    }
    setLoading(state === null)
    const next = await fetchAudioState({ signal, fetchImpl })
    if (signal?.aborted) return
    setLoading(false)
    if (next) {
      setError(null)
      onStateChangeRef.current(next)
    } else if (state === null) {
      onStateChangeRef.current(null)
    }
  }

  useEffect(() => {
    const controller = new AbortController()
    void refresh(controller.signal)
    return () => controller.abort()
    // Refresh once on open.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [fetchImpl])

  async function applyConfig(patch: AudioConfigPatch) {
    setBusy(true)
    setError(null)
    const next = await updateAudioConfig(patch, { fetchImpl })
    setBusy(false)
    if (next) {
      onStateChangeRef.current(next)
    } else {
      setError('Não foi possível atualizar a saída de áudio.')
    }
  }

  async function handleStopCue() {
    setBusy(true)
    setError(null)
    const next = await stopCue({ fetchImpl })
    setBusy(false)
    if (next) {
      onStateChangeRef.current(next)
    } else {
      setError('Não foi possível parar a prévia.')
    }
  }

  function handleDialogKeyDown(event: KeyboardEvent<HTMLElement>) {
    if (event.key === 'Escape') {
      event.preventDefault()
      event.stopPropagation()
      onClose()
      return
    }
    // Keep Space from reaching the Room window listener behind the dialog.
    if (event.key === ' ') {
      event.stopPropagation()
    }
  }

  const devices = state?.devices ?? []
  const mainList = state?.mainDevice && !devices.includes(state.mainDevice)
    ? [state.mainDevice, ...devices]
    : devices
  const cueList = state?.cueDevice && !devices.includes(state.cueDevice)
    ? [state.cueDevice, ...devices]
    : devices
  const cuePercent = state ? Math.round(state.cueVolume * 100) : 100
  const cuePlaying = state?.cuePlaying ?? null

  return <div className="audio-outputs-backdrop">
    <div className="audio-outputs-scrim" aria-hidden="true" onClick={onClose} />
    <section
      className="audio-outputs-dialog"
      role="dialog"
      aria-modal="true"
      aria-labelledby={titleId}
      aria-describedby={noteId}
      onKeyDown={handleDialogKeyDown}>
      <div className="audio-outputs-header">
        <div className="audio-outputs-title">
          <Headphones aria-hidden="true" />
          <h2 id={titleId} className="title">Pista e Fone (Pré-escuta)</h2>
        </div>
        <button ref={closeButtonRef} type="button" className="icon" aria-label="Fechar" title="Fechar" onClick={onClose}>
          <X size={16} aria-hidden="true" />
        </button>
      </div>

      <p id={noteId} className="audio-outputs-note">
        Escolha a saída da pista e um fone separado para ouvir trechos sem interromper a festa.
      </p>

      {loading && !state ? (
        <p className="audio-outputs-message">Carregando saídas de áudio…</p>
      ) : !state ? (
        <div className="audio-outputs-empty">
          <p className="audio-outputs-message">
            As saídas de áudio separadas estão disponíveis quando o deejAi roda no aplicativo.
          </p>
          <button type="button" onClick={() => void refresh()}>Tentar de novo</button>
        </div>
      ) : (
        <div className="audio-outputs-body">
          {cuePlaying && (
            <div className="audio-outputs-banner" role="status">
              <div className="audio-outputs-banner-info">
                <span className="audio-outputs-badge">
                  <Headphones size={14} aria-hidden="true" />
                  <span>{cuePlaying.kind === 'voice' ? 'Prévia da voz' : 'Prévia no fone'}</span>
                </span>
                <strong className="name">{cuePlaying.label || 'Prévia tocando'}</strong>
                <small className="number">
                  {clock(cuePlaying.positionSeconds)}
                  {cuePlaying.endSeconds > 0 ? ` / ${clock(cuePlaying.endSeconds)}` : ''}
                </small>
              </div>
              <button type="button" className="audio-outputs-stop" disabled={busy} onClick={() => void handleStopCue()}>
                <Square size={14} aria-hidden="true" />
                <span>Parar prévia</span>
              </button>
            </div>
          )}

          <div className="audio-outputs-field">
            <label htmlFor={mainId}>Saída principal (Pista)</label>
            <NativeSelect
              ref={mainSelectRef}
              id={mainId}
              aria-label="Saída principal (Pista)"
              value={state.mainDevice}
              disabled={busy}
              onChange={event => void applyConfig({ main: event.target.value })}>
              <option value="">Padrão do sistema</option>
              {mainList.map(device => <option key={device} value={device}>{device}</option>)}
            </NativeSelect>
          </div>

          <div className="audio-outputs-field">
            <label htmlFor={cueId}>Saída do fone (Pré-escuta)</label>
            <NativeSelect
              id={cueId}
              aria-label="Saída do fone (Pré-escuta)"
              value={state.cueDevice}
              disabled={busy}
              onChange={event => void applyConfig({ cue: event.target.value })}>
              <option value="">Desligado (sem fone separado)</option>
              {cueList.map(device => <option key={device} value={device}>{device}</option>)}
            </NativeSelect>
            {!state.cueDevice && (
              <small className="soft">Sem fone separado, ouvir um trecho pausa a pista temporariamente.</small>
            )}
          </div>

          {state.cueDevice && (
            <div className="audio-outputs-field">
              <div className="audio-outputs-vol-head">
                <label htmlFor={volId}>Volume do fone</label>
                <span className="number soft">{cuePercent}%</span>
              </div>
              <div className="audio-outputs-vol-row">
                {cuePercent === 0 ? <VolumeX size={16} aria-hidden="true" /> : <Volume2 size={16} aria-hidden="true" />}
                <input
                  id={volId}
                  type="range"
                  className="audio-outputs-slider"
                  aria-label="Volume do fone"
                  aria-valuetext={`${cuePercent}%`}
                  min={0}
                  max={100}
                  step={5}
                  value={cuePercent}
                  onChange={event => {
                    const nextPct = Number(event.target.value)
                    if (!Number.isFinite(nextPct)) return
                    onStateChangeRef.current({ ...state, cueVolume: nextPct / 100 })
                    void applyConfig({ vol: nextPct / 100 })
                  }}
                />
              </div>
            </div>
          )}

          <div className="audio-outputs-field">
            <span className="audio-outputs-label">Quando nenhuma prévia estiver tocando no fone</span>
            <Radios
              label="Quando nenhuma prévia estiver tocando no fone"
              className="audio-outputs-radios"
              value={state.cueIdle}
              pick={idle => void applyConfig({ idle })}
              options={idleOptions.map(({ value, name, detail }) => ({
                value,
                name,
                help: detail,
                children: <span className="audio-outputs-radio-text"><strong>{name}</strong><small>{detail}</small></span>,
              }))}
            />
          </div>

          {error && <p className="error">{error}</p>}
        </div>
      )}

      <div className="audio-outputs-footer">
        <button type="button" onClick={onClose}>Fechar</button>
      </div>
    </section>
  </div>
}
