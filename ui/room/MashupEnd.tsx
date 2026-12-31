import { Play, RotateCcw, Search, Square } from 'lucide-react'
import { useEffect, useRef, useState, type KeyboardEvent, type PointerEvent } from 'react'
import { flushSync } from 'react-dom'
import { playCueSlice, stopCue, type AudioOutputsState, type CueSliceRequest } from './audioCue'
import { holdPointer } from './holdPointer'
import { fetchLyrics, isLyricsEnabled, setLyricsEnabled, sungLines, type LyricsResult, type SungLine } from './lyrics'
import { Radios } from './Radios'
import type { Song } from './state'
import { clock } from './texts'

/** The engine refuses a mashup shorter than this, and says why. Here the person sees it before asking. */
const shortest = 20

const lengths = {
  normal: { name: 'Normal', seconds: 30, detail: '~30 s' },
  short: { name: 'Curto', seconds: 20, detail: '~20 s' },
}

/** Changes with everything that is asked to LRCLIB, so the lyrics and the end of one song never stay for another. */
export const voiceKey = ({ id, name, artist, seconds }: Song) => JSON.stringify([id, name, artist, seconds])

/** The chosen mashup cut end on the voice song. `key` ties it to that exact voice song. */
export type MashupEndPick = {
  key: string
  end: number
  line?: SungLine
}

function normalizeSearch(value: string): string {
  return value.normalize('NFD').replace(/[\u0300-\u036f]/g, '').toLowerCase()
}

function nearestValidLine(validLines: SungLine[], targetSeconds: number): SungLine {
  let closest = validLines[0]
  let bestDist = Math.abs(closest.end - targetSeconds)
  for (const candidate of validLines) {
    const dist = Math.abs(candidate.end - targetSeconds)
    if (dist < bestDist) {
      bestDist = dist
      closest = candidate
    }
  }
  return closest
}

/** Visual mashup end selector: mini-timeline bar, clickable highlighted lyrics, and voice slice cue preview. */
export function MashupEnd({
  voice,
  pick,
  short,
  voiceColor,
  playbackPosition,
  audioState,
  onPlayCue,
  onStopCue,
  pickEnd,
  pickShort,
}: {
  voice: Song
  pick?: MashupEndPick
  short: boolean
  voiceColor?: string
  playbackPosition?: number
  audioState?: AudioOutputsState | null
  onPlayCue?: (request: CueSliceRequest) => Promise<AudioOutputsState | null>
  onStopCue?: () => Promise<AudioOutputsState | null>
  pickEnd: (next?: MashupEndPick) => void
  pickShort: (short: boolean) => void
}) {
  const { id, name, artist, seconds } = voice
  const key = voiceKey(voice)

  const autoButton = useRef<HTMLButtonElement>(null)
  const timelineRef = useRef<HTMLDivElement>(null)
  const stopDrag = useRef<(() => void) | undefined>(undefined)

  const [enabled, setEnabled] = useState(isLyricsEnabled)
  const [found, setFound] = useState<{ key: string, result: LyricsResult }>()
  const [attempt, setAttempt] = useState(0)
  const [filter, setFilter] = useState('')
  const [localAudio, setLocalAudio] = useState<AudioOutputsState | null>(null)
  const [cueBusy, setCueBusy] = useState(false)

  useEffect(() => () => stopDrag.current?.(), [])

  // Clear filter when switching to another voice song.
  const prevKeyRef = useRef(key)
  if (prevKeyRef.current !== key) {
    prevKeyRef.current = key
    if (filter) setFilter('')
  }

  useEffect(() => {
    if (!enabled) return
    // The panel of the lyrics may have turned them off meanwhile, and then nothing else can be sent.
    if (!isLyricsEnabled()) return setEnabled(false)
    const stop = new AbortController()
    const show = (result: LyricsResult) => { if (!stop.signal.aborted) setFound({ key, result }) }
    fetchLyrics({ id, name, artist, seconds }, { signal: stop.signal })
      .then(show, () => show({ status: 'error', message: 'A busca da letra falhou.' }))
    return () => stop.abort()
  }, [enabled, key, id, name, artist, seconds, attempt])

  const result = found?.key === key ? found.result : undefined
  const lines = result?.status === 'synced' ? sungLines(result.lines, seconds) : []
  const validLines = lines.filter(item => item.end >= shortest)
  const length = lengths[short ? 'short' : 'normal']

  const totalSeconds = seconds != null && seconds > 0
    ? seconds
    : lines.length > 0
      ? lines[lines.length - 1].end
      : undefined
  const canPickOnBar = Boolean(totalSeconds && (totalSeconds >= shortest || validLines.length > 0))

  const windowEnd = pick
    ? pick.end
    : totalSeconds ?? length.seconds
  const windowStart = Math.max(0, windowEnd - length.seconds)

  const clampedEnd = totalSeconds ? Math.min(totalSeconds, Math.max(0, windowEnd)) : windowEnd
  const clampedStart = totalSeconds ? Math.min(clampedEnd, Math.max(0, windowStart)) : windowStart
  const startPct = totalSeconds ? (clampedStart / totalSeconds) * 100 : 0
  const endPct = totalSeconds ? (clampedEnd / totalSeconds) * 100 : 100
  const widthPct = totalSeconds ? Math.max(2, endPct - startPct) : 100
  const minPct = totalSeconds ? Math.min(100, (shortest / totalSeconds) * 100) : 0
  const nowPct = totalSeconds && playbackPosition !== undefined && playbackPosition >= 0 && playbackPosition <= totalSeconds
    ? (playbackPosition / totalSeconds) * 100
    : undefined

  // Determine which synced lyric lines fall inside the [windowStart, windowEnd] preview window.
  const selectedIndex = pick?.line
    ? lines.findIndex(item => item.time === pick.line!.time && item.text === pick.line!.text)
    : -1

  const inWindowSet = new Set<number>()
  let firstInWindowIndex = -1
  for (let i = 0; i < lines.length; i++) {
    const item = lines[i]
    const inside = selectedIndex >= 0
      ? i === selectedIndex || (i < selectedIndex && item.end > windowStart + 0.05 && item.time < windowEnd)
      : item.end > windowStart + 0.05 && item.time < windowEnd
    if (inside) {
      inWindowSet.add(i)
      if (firstInWindowIndex === -1) firstInWindowIndex = i
    }
  }

  const effectiveAudio = audioState !== undefined ? audioState : localAudio
  const hasCueDevice = Boolean(effectiveAudio?.cueDevice)
  const isPlayingVoiceCue = Boolean(
    effectiveAudio?.cuePlaying
    && effectiveAudio.cuePlaying.songId === voice.id
    && effectiveAudio.cuePlaying.kind === 'voice',
  )

  function selectAtSeconds(targetSeconds: number) {
    if (!totalSeconds || !canPickOnBar) return
    if (validLines.length > 0) {
      const snapped = nearestValidLine(validLines, targetSeconds)
      pickEnd({ key, end: snapped.end, line: snapped })
      return
    }
    const clamped = Math.min(totalSeconds, Math.max(shortest, targetSeconds))
    const rounded = Math.abs(clamped - totalSeconds) < 0.5 ? totalSeconds : Math.round(clamped)
    pickEnd({ key, end: rounded })
  }

  function handleTimelinePointerDown(event: PointerEvent<HTMLDivElement>) {
    if (event.button !== 0 || !totalSeconds || !canPickOnBar) return
    stopDrag.current?.()
    const bar = event.currentTarget
    const toSeconds = ({ clientX }: { clientX: number }) => {
      const { left, width } = bar.getBoundingClientRect()
      if (width <= 0) return clampedEnd
      const ratio = Math.min(1, Math.max(0, (clientX - left) / width))
      return ratio * totalSeconds
    }
    selectAtSeconds(toSeconds(event))
    const listening = new AbortController()
    const stop = stopDrag.current = () => {
      listening.abort()
      stopDrag.current = undefined
    }
    holdPointer(event, listening, {
      move: moved => selectAtSeconds(toSeconds(moved)),
      drop: dropped => { selectAtSeconds(toSeconds(dropped)); stop() },
      cancel: stop,
    })
  }

  function handleTimelineKeyDown(event: KeyboardEvent<HTMLDivElement>) {
    if (!totalSeconds || !canPickOnBar) return
    if (validLines.length > 0) {
      const currentValidIndex = selectedIndex >= 0
        ? validLines.findIndex(item => item.time === lines[selectedIndex].time && item.text === lines[selectedIndex].text)
        : validLines.findIndex(item => item.end >= windowEnd - 0.05)
      const baseIndex = currentValidIndex >= 0 ? currentValidIndex : validLines.length - 1
      let nextIndex: number | undefined
      if (event.key === 'ArrowLeft' || event.key === 'ArrowDown') nextIndex = Math.max(0, baseIndex - 1)
      else if (event.key === 'ArrowRight' || event.key === 'ArrowUp') nextIndex = Math.min(validLines.length - 1, baseIndex + 1)
      else if (event.key === 'Home') nextIndex = 0
      else if (event.key === 'End') nextIndex = validLines.length - 1
      if (nextIndex === undefined) return
      event.preventDefault()
      const chosen = validLines[nextIndex]
      pickEnd({ key, end: chosen.end, line: chosen })
      return
    }
    const step = event.shiftKey ? 5 : 1
    let nextSeconds: number | undefined
    if (event.key === 'ArrowLeft' || event.key === 'ArrowDown') nextSeconds = Math.max(shortest, clampedEnd - step)
    else if (event.key === 'ArrowRight' || event.key === 'ArrowUp') nextSeconds = Math.min(totalSeconds, clampedEnd + step)
    else if (event.key === 'Home') nextSeconds = shortest
    else if (event.key === 'End') nextSeconds = totalSeconds
    if (nextSeconds === undefined) return
    event.preventDefault()
    selectAtSeconds(nextSeconds)
  }

  async function toggleVoiceCue() {
    if (cueBusy) return
    setCueBusy(true)
    try {
      if (isPlayingVoiceCue) {
        const next = await (onStopCue ? onStopCue() : stopCue())
        if (audioState === undefined && next) setLocalAudio(next)
      } else {
        const req: CueSliceRequest = {
          songId: voice.id,
          start: windowStart,
          end: windowEnd,
          kind: 'voice',
        }
        const next = await (onPlayCue ? onPlayCue(req) : playCueSlice(req))
        if (audioState === undefined && next) setLocalAudio(next)
      }
    } finally {
      setCueBusy(false)
    }
  }

  // Keep focus inside the panel when a button disappears so Space never accidentally pauses the main player.
  function focusFallback() {
    if (timelineRef.current) timelineRef.current.focus()
    else autoButton.current?.focus()
  }

  function enable() {
    setLyricsEnabled(true)
    flushSync(() => setEnabled(true))
    focusFallback()
  }

  function retry() {
    setFound(undefined)
    setAttempt(count => count + 1)
    focusFallback()
  }

  function resetToAuto() {
    pickEnd(undefined)
    autoButton.current?.focus()
  }

  const normalizedFilter = normalizeSearch(filter.trim())
  const visibleLines = lines
    .map((item, index) => ({ item, index }))
    .filter(({ item }) => !normalizedFilter || normalizeSearch(item.text).includes(normalizedFilter))

  const sliceSeconds = Math.max(0, Math.round(windowEnd - windowStart))

  return <div className="mix-end">
    <div className="mix-end-panel" role="group" aria-label="Até onde vai o mashup">
      <div className="mix-end-header">
        <div className="mix-end-heading">
          <strong aria-hidden="true">Até onde vai o mashup</strong>
          <Radios
            label="Duração"
            className="mix-duration-radios"
            value={short ? 'short' : 'normal'}
            pick={value => pickShort(value === 'short')}
            options={(['normal', 'short'] as const).map(value => {
              const { name: label, detail } = lengths[value]
              return {
                value,
                name: label,
                help: `${label} (${detail})`,
                children: <span className="mix-length">{label} <small>({detail})</small></span>,
              }
            })}
          />
        </div>
        <div className="mix-end-actions">
          <button
            ref={autoButton}
            type="button"
            className="mix-auto-btn"
            aria-pressed={!pick}
            onClick={resetToAuto}>
            <RotateCcw size={14} aria-hidden="true" />
            <span>Automático</span>
          </button>
          <button
            type="button"
            className={isPlayingVoiceCue ? 'mix-cue-btn playing' : 'mix-cue-btn'}
            aria-pressed={isPlayingVoiceCue}
            aria-busy={cueBusy || undefined}
            onClick={() => void toggleVoiceCue()}>
            {isPlayingVoiceCue ? (
              <>
                <Square size={14} aria-hidden="true" />
                <span>Parar trecho</span>
              </>
            ) : (
              <>
                <Play size={14} aria-hidden="true" />
                <span>Ouvir trecho da voz</span>
                <small>{hasCueDevice ? '(no fone)' : '(pausa pista)'}</small>
              </>
            )}
          </button>
        </div>
      </div>

      {totalSeconds !== undefined && (
        <div className="mix-timeline-wrap" style={voiceColor ? { color: voiceColor } : undefined}>
          <div className="mix-timeline-labels">
            <span className="number soft">00:00</span>
            <span className="mix-timeline-range number">
              {clock(clampedStart)} → {clock(clampedEnd)} · ~{sliceSeconds} s
            </span>
            <span className="number soft">{clock(totalSeconds)}</span>
          </div>
          <div
            ref={timelineRef}
            className={canPickOnBar ? 'mix-timeline-track' : 'mix-timeline-track disabled'}
            role="slider"
            tabIndex={0}
            aria-label="Fim do trecho da voz"
            aria-describedby="mashup-preview"
            aria-disabled={!canPickOnBar || undefined}
            aria-valuemin={Math.min(shortest, Math.floor(totalSeconds))}
            aria-valuemax={Math.floor(totalSeconds)}
            aria-valuenow={Math.round(clampedEnd)}
            aria-valuetext={`${clock(clampedStart)} até ${clock(clampedEnd)}`}
            onPointerDown={handleTimelinePointerDown}
            onKeyDown={handleTimelineKeyDown}>
            {minPct > 0 && <span className="mix-timeline-min" style={{ width: `${minPct}%` }} aria-hidden="true" />}
            {lines.map((item, idx) => (
              <span
                key={idx}
                className={item.end < shortest ? 'mix-timeline-tick short' : 'mix-timeline-tick'}
                style={{ left: `${Math.min(100, (item.end / totalSeconds) * 100)}%` }}
                aria-hidden="true"
              />
            ))}
            <span
              className="mix-timeline-window"
              style={{ left: `${startPct}%`, width: `${widthPct}%` }}
              aria-hidden="true"
            />
            {nowPct !== undefined && (
              <span className="mix-timeline-now" style={{ left: `${nowPct}%` }} aria-hidden="true" />
            )}
            <span className="mix-timeline-handle" style={{ left: `${endPct}%` }} aria-hidden="true" />
          </div>
          <small className="soft">
            {lines.length > 0
              ? 'Clique ou arraste na barra (ou escolha um verso abaixo) para marcar onde a voz termina.'
              : 'Clique ou arraste na barra para escolher onde a voz termina (mínimo de 20 s).'}
          </small>
        </div>
      )}

      <div className="mix-lyrics-section">
        {enabled ? (
          <>
            <div className="mix-lyrics-status-row">
              <small role="status">
                {!result
                  ? 'Buscando a letra…'
                  : result.status === 'error'
                    ? result.message + ' O mashup funciona mesmo sem a letra.'
                    : lines.length
                      ? 'Clique no último verso que o mashup canta. O trecho destacado entra na mistura.'
                      : 'Sem letra sincronizada para escolher o fim.'}
              </small>
              {result?.status === 'error' && (
                <button type="button" onClick={retry}>Buscar de novo</button>
              )}
            </div>

            {lines.length > 0 && (
              <>
                <div className="mix-lyrics-search">
                  <Search size={14} aria-hidden="true" />
                  <input
                    type="search"
                    className="mix-lyrics-filter"
                    aria-label="Filtrar verso"
                    placeholder="Filtrar verso…"
                    value={filter}
                    onChange={event => setFilter(event.target.value)}
                    onKeyDown={event => {
                      if (event.key === 'Escape' && filter) {
                        event.preventDefault()
                        event.stopPropagation()
                        setFilter('')
                      }
                    }}
                  />
                </div>
                {visibleLines.length === 0 ? (
                  <p className="soft">Nenhum verso encontrado para «{filter}».</p>
                ) : (
                  <ul className="mix-lyrics-list" aria-label="Versos da voz" style={voiceColor ? { color: voiceColor } : undefined}>
                    {visibleLines.map(({ item, index }) => {
                      const tooShort = item.end < shortest
                      const isSelected = index === selectedIndex
                      const inWindow = inWindowSet.has(index)
                      const isFirstInWindow = index === firstInWindowIndex
                      const rowClass = [
                        'mix-lyric-btn',
                        inWindow ? 'in-window' : '',
                        isSelected ? 'selected' : '',
                        tooShort ? 'too-short' : '',
                      ].filter(Boolean).join(' ')
                      return <li key={`${item.time}-${index}`}>
                        <button
                          type="button"
                          className={rowClass}
                          disabled={tooShort}
                          aria-pressed={isSelected}
                          onClick={() => pickEnd({ key, end: item.end, line: item })}>
                          <span className="number mix-lyric-time">{clock(item.time)}</span>
                          <span className="mix-lyric-text name">{item.text}</span>
                          <span className="mix-lyric-tags">
                            {tooShort && <span className="mix-tag muted">Curto demais</span>}
                            {isFirstInWindow && <span className="mix-tag start">Início aprox.</span>}
                            {isSelected && <span className="mix-tag end">Fim do corte</span>}
                          </span>
                        </button>
                      </li>
                    })}
                  </ul>
                )}
              </>
            )}
          </>
        ) : (
          <div className="mix-lyrics-consent">
            <small>Para escolher pela letra, o app envia nome, autor e duração da música que canta ao LRCLIB, um site de letras.</small>
            <button type="button" onClick={enable}>Ativar letras</button>
          </div>
        )}
      </div>

      <p id="mashup-preview" className="soft name">
        <strong>Prévia do corte:</strong>{' '}
        {pick?.line
          ? `Vai até a linha «${pick.line.text}» (${clock(pick.line.time)}) · janela ${clock(windowStart)} → ${clock(windowEnd)} (cerca de ${Math.min(length.seconds, Math.floor(pick.end))} s)`
          : pick
            ? `Vai até ${clock(pick.end)} · janela ${clock(windowStart)} → ${clock(windowEnd)} (cerca de ${Math.min(length.seconds, Math.floor(pick.end))} s)`
            : `Até o fim (automático) · duração ${short ? 'curta' : 'normal'}`}. O áudio é preparado quando você aceitar.
      </p>
    </div>
  </div>
}
