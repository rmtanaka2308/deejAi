import { AudioLines, Check, createLucideIcon, Layers, Mic, X } from 'lucide-react'
import { useEffect, useId, useLayoutEffect, useMemo, useRef, useState, type MouseEvent } from 'react'
import { IconButton } from './IconButton'
import { changeType, closest, editKey, type EditorDraft } from './rules'
import { applyDraft } from './rules'
import type { Duration, EditorWaveforms, QueuedSong, RoomAction, RoomState, Transition, TransitionType } from './state'
import { SuggestionKind } from './Suggestion'
import { mashupChoice, orderWaits, seconds, transitions } from './texts'
import { transitionIcons } from './TransitionIcons'
import { loadWaveformPeaks, waveformPath, type LoadedSpectrum, type SpectrumReader } from './waveform'

const types = Object.keys(transitions) as TransitionType[]
type ChoiceType = TransitionType | 'mashup'

/** The library has none of these, so they follow its lines: the same rows of the queue, held or being arranged. */
const rows = ['M3 5h8', 'M3 12h8', 'M3 19h8'].map((d): ['path', Record<string, string>] => ['path', { d, key: d }])
const QueueWaits = createLucideIcon('queue-waits', [...rows, ['path', { d: 'M16 6v12M20 6v12', key: 'pause' }]])
const QueueGoesOn = createLucideIcon('queue-goes-on', [...rows, ['path', { d: 'M18 5v14m-3-11 3-3 3 3m-6 8 3 3 3-3', key: 'arrows' }]])

const barCountOf = (type: TransitionType, duration: Duration): number | undefined => {
  if (duration.window) return duration.window.bars
  // Fallback for scenes/tests without window metadata: only aligned crossfade/bassSwap with whole 4-beat bars.
  if ((type === 'crossfade' || type === 'bassSwap') && duration.beats >= 4 && Number.isInteger(duration.beats) && duration.beats % 4 === 0)
    return duration.beats / 4
  return undefined
}

const formatDurationOption = (type: TransitionType, duration: Duration): string => {
  const bars = barCountOf(type, duration)
  if (!bars) return `${duration.seconds} s`
  return `${bars} ${bars === 1 ? 'compasso' : 'compassos'} · ${duration.seconds} s`
}

const curveStyle = {
  volume: { color: 'var(--track-mint)', dash: undefined, top: 24, height: 50 },
  bass: { color: 'var(--track-peach)', dash: '8 4', top: 34, height: 48 },
} as const

/** Level in [0, 1] of each curve along normalized passage time `t` in [0, 1]. */
function curveLevel(type: TransitionType, key: 'volume' | 'bass', incoming: boolean, beats: number, t: number): number {
  if (type === 'cut') return key === 'volume' ? (incoming ? (t >= 0.5 ? 1 : 0) : (t < 0.5 ? 1 : 0)) : 0
  if (type === 'crossfade') return incoming ? t : 1 - t
  if (type === 'bassSwap') {
    if (key === 'volume') return incoming ? Math.min(1, t * 2) : Math.max(0, 1 - (t - 0.5) * 2)
    const halfSwap = 0.5 / Math.max(1, beats)
    const rise = Math.max(0, Math.min(1, (t - (0.5 - halfSwap)) / (2 * halfSwap)))
    return incoming ? rise : 1 - rise
  }
  // Subida (fade): outgoing falls before incoming finishes rising; incoming bass enters at the end.
  if (key === 'volume') {
    if (!incoming) return Math.max(0, 1 - t / 0.7)
    return Math.max(0, Math.min(1, (t - 0.35) / 0.65))
  }
  if (!incoming) return 1
  return Math.max(0, Math.min(1, (t - 0.85) / 0.15))
}

function curvePath(type: TransitionType, key: 'volume' | 'bass', incoming: boolean, beats: number, x0: number, x1: number): string {
  const { top, height } = curveStyle[key]
  const xAt = (t: number) => x0 + (x1 - x0) * t
  const yAt = (level: number) => top + height * (1 - level)
  if (type === 'cut') {
    const mid = (x0 + x1) / 2
    return incoming
      ? `M${mid.toFixed(1)} ${yAt(0).toFixed(1)}V${yAt(1).toFixed(1)}`
      : `M${mid.toFixed(1)} ${yAt(1).toFixed(1)}V${yAt(0).toFixed(1)}`
  }
  const steps = 64
  const points: string[] = []
  for (let i = 0; i <= steps; ++i) {
    const t = i / steps
    points.push(`${xAt(t).toFixed(1)} ${yAt(curveLevel(type, key, incoming, beats, t)).toFixed(1)}`)
  }
  return `M${points.join('L')}`
}

type RangeSpec = { mediaId: string, sampleRate: number, startSample: number, endSample: number }

function useSongWaveform(readSpectrum: SpectrumReader | undefined, spec: RangeSpec | undefined): LoadedSpectrum {
  const [loaded, setLoaded] = useState<{ key: string, value: LoadedSpectrum }>({ key: '', value: { state: 'none' } })
  const key = spec && readSpectrum
    ? `${spec.mediaId}|${spec.sampleRate}|${Math.floor(spec.startSample)}|${Math.ceil(spec.endSample)}`
    : ''

  useEffect(() => {
    if (!readSpectrum || !spec || !key) return
    let cancelled = false
    let timer: ReturnType<typeof setTimeout> | undefined

    async function load() {
      const value = await loadWaveformPeaks(readSpectrum!, spec!.mediaId, spec!.sampleRate, spec!.startSample, spec!.endSample)
      if (cancelled) return
      setLoaded({ key, value })
      if (value.state === 'pending') timer = setTimeout(() => { void load() }, 700)
    }

    void load()
    return () => {
      cancelled = true
      clearTimeout(timer)
    }
  }, [readSpectrum, key])

  if (!key) return { state: 'none' }
  return loaded.key === key ? loaded.value : { state: 'pending' }
}

function waveformRanges(
  waveforms: EditorWaveforms | undefined,
  duration: Duration | undefined,
  type: TransitionType,
  bars: number | undefined,
): { outSpec?: RangeSpec, inSpec?: RangeSpec, contextRatio: number } {
  if (!waveforms) return { contextRatio: bars ? 1 / (bars + 2) : 0.14 }
  const { sampleRate, outgoing, incoming } = waveforms
  if (type === 'cut' || !duration?.window) {
    const contextSeconds = 4
    const outContext = Math.round(contextSeconds * sampleRate * outgoing.speed)
    const inContext = Math.round(contextSeconds * sampleRate * incoming.speed)
    return {
      contextRatio: 0.14,
      outSpec: {
        mediaId: outgoing.mediaId, sampleRate,
        startSample: Math.max(outgoing.minSample, outgoing.maxSample - outContext),
        endSample: outgoing.maxSample,
      },
      inSpec: {
        mediaId: incoming.mediaId, sampleRate,
        startSample: incoming.minSample,
        endSample: Math.min(incoming.maxSample, incoming.minSample + inContext),
      },
    }
  }
  const w = duration.window
  const contextRatio = bars ? 1 / (bars + 2) : 0.14
  const contextSeconds = bars
    ? w.durationSeconds / bars
    : w.durationSeconds * (contextRatio / (1 - 2 * contextRatio))
  const outContext = Math.round(contextSeconds * sampleRate * w.outgoingSpeed)
  const inContext = Math.round(contextSeconds * sampleRate * w.incomingSpeed)
  return {
    contextRatio,
    outSpec: {
      mediaId: outgoing.mediaId, sampleRate,
      startSample: Math.max(outgoing.minSample, w.outgoingStartSample - outContext),
      endSample: Math.min(outgoing.maxSample, w.outgoingEndSample),
    },
    inSpec: {
      mediaId: incoming.mediaId, sampleRate,
      startSample: Math.max(incoming.minSample, w.incomingStartSample),
      endSample: Math.min(incoming.maxSample, w.incomingEndSample + inContext),
    },
  }
}

/**
 * Edits the transition into `song` with stacked real waveforms, passage window, bar grid (when available),
 * and only the controls that work today (type and duration). Give each opening its own key, so it starts fresh.
 */
export function Editor({ editor, song, automaticOrder, readSpectrum, act, say }: {
  editor: NonNullable<RoomState['editor']>, song: QueuedSong, automaticOrder?: boolean
  readSpectrum?: SpectrumReader
  act: (action: RoomAction) => void, say: (text: string) => void
}) {
  const { from, transition, choices, mashup, waveforms } = editor
  const id = useId()
  const typeId = id + 'type'
  const durationId = id + 'duration'
  const blockedId = id + 'blocked'
  const reasonId = id + 'reason'
  const section = useRef<HTMLElement>(null)
  const typeSelect = useRef<HTMLSelectElement>(null)

  // Focus the first control (Tipo) when the editor opens without scrolling the header out of view.
  useLayoutEffect(() => typeSelect.current?.focus({ preventScroll: true }), [])

  const [inside, setInside] = useState(true)
  const [onWaits, setOnWaits] = useState(false)
  const [asked, setAsked] = useState<EditorDraft>()
  const [picked, setPicked] = useState<Transition>()

  const isMashup = asked === 'mashup' || (!asked && !!mashup?.bridgeId)
  const draft = closest(editor, asked && asked !== 'mashup' ? asked : transition)
  const { durations, reason, blocked } = isMashup ? { durations: [], reason: undefined, blocked: mashup?.blocked } : choices[draft.type]
  const currentDuration = durations.find(d => d.beats === draft.beats)
  const barCount = !isMashup && currentDuration ? barCountOf(draft.type, currentDuration) : undefined
  const suggestion = song.blocked || mashup?.bridgeId ? undefined : editor.suggestion

  const hasChanged = isMashup
    ? !mashup?.bridgeId
    : !!mashup?.bridgeId || draft.type !== transition.type || draft.beats !== transition.beats
  const saveBlocked = song.blocked ?? blocked
  const canSave = hasChanged && !saveBlocked

  const blockedNotes = useMemo(() => {
    const groups = new Map<string, string[]>()
    for (const type of types) {
      const why = choices[type].blocked
      if (!why) continue
      const names = groups.get(why) ?? []
      names.push(transitions[type].name)
      groups.set(why, names)
    }
    if (mashup?.blocked) {
      const names = groups.get(mashup.blocked) ?? []
      names.push(mashupChoice.name)
      groups.set(mashup.blocked, names)
    }
    return [...groups.entries()].map(([why, names]) => `${names.join(', ')}: ${why}`)
  }, [choices, mashup])

  const mashupNote = isMashup
    ? (mashup?.bridgeId ? `Voz de ${from} sobre a base de ${song.name}. Escolha outro tipo acima para tirar o mashup.`
      : mashup?.reason ? `${mashupChoice.help} ${mashup.reason}` : mashupChoice.help)
    : undefined
  const durationNote = song.blocked ?? blocked ?? (isMashup ? mashupNote : reason)

  const ranges = waveformRanges(waveforms, currentDuration, draft.type, barCount)
  const outWave = useSongWaveform(readSpectrum, isMashup ? undefined : ranges.outSpec)
  const inWave = useSongWaveform(readSpectrum, isMashup ? undefined : ranges.inSpec)
  const loadingWaves = !isMashup && (outWave.state === 'pending' || inWave.state === 'pending')

  const windowLeft = ranges.contextRatio * 100
  const x0 = ranges.contextRatio * 1000
  const x1 = (1 - ranges.contextRatio) * 1000
  const showBass = !isMashup && (draft.type === 'bassSwap' || draft.type === 'fade')

  function pickType(type: ChoiceType) {
    if (type === 'mashup') {
      if (mashup?.blocked) return
      setAsked('mashup')
      return
    }
    if (choices[type].blocked) return
    const next = changeType(editor, type, picked)
    setAsked(next)
    if (next.seconds) say(`Duração: ${seconds(next.seconds)}.`)
  }

  function pickDuration(beats: number) {
    const found = durations.find(d => d.beats === beats)
    if (!found) return
    const next = { type: draft.type, ...found }
    setAsked(next)
    setPicked(next)
  }

  const keys = inside && !asked
  const tabKey = keys && !onWaits
  const answer = (type: 'acceptSuggestion' | 'dismissSuggestion') => ({
    className: 'answer',
    onMouseDown: (event: MouseEvent) => event.preventDefault(),
    onClick: () => act({ type, suggestionId: suggestion!.id }),
  })
  const Suggested = suggestion && transitionIcons[suggestion.transition.type]

  const durationHint = isMashup ? 'Definida pelo mashup'
    : draft.type === 'cut' ? 'Sem sobreposição'
    : barCount ? '4 batidas por compasso'
    : 'Sem grade de batidas'

  const chartSummary = isMashup
    ? `Mashup entre ${from} e ${song.name}.`
    : `${from} sai e ${song.name} entra. Tipo: ${transitions[draft.type].name}.` +
      (currentDuration ? ` Duração: ${formatDurationOption(draft.type, currentDuration)}.` : '')

  const statusText = song.blocked
    ? song.blocked
    : hasChanged
      ? 'Alterações sem salvar'
      : loadingWaves
        ? 'Carregando ondas…'
        : ''

  return <section ref={section} className="panel editor" aria-labelledby={id} data-song={song.id} data-tip-outside=""
    onFocus={() => setInside(true)}
    onBlur={event => { if (!event.currentTarget.contains(event.relatedTarget)) setInside(false) }}
    onKeyDown={event => {
      const action = editKey(event, { suggestion, touched: !!asked })
      if (!action) return
      event.preventDefault()
      act(action === 'cancel' ? { type: 'cancelTransition' } : action)
    }}>
    <div className="editor-head">
      <h3 className="title" id={id}>Transição · {from} → {song.name}</h3>
      {automaticOrder && editor.orderWaits !== undefined && <IconButton icon={editor.orderWaits ? QueueWaits : QueueGoesOn}
        name={orderWaits.name} tip={editor.orderWaits ? orderWaits.on : orderWaits.off} aria-pressed={editor.orderWaits}
        className="icon waits" onClick={() => act({ type: 'setOrderWaits', on: !editor.orderWaits })}
        onFocus={() => setOnWaits(true)} onBlur={() => setOnWaits(false)}
        onKeyDown={event => { if (event.key === 'Tab') event.stopPropagation() }}>
        {editor.orderWaits && <span className="dot" />}</IconButton>}
    </div>

    <div className={isMashup ? 'chart mashup-chart' : 'chart'} role="img" aria-label={chartSummary} data-bars={barCount ?? ''}>
      {isMashup ? <div className="mashup-visual" aria-hidden="true">
        <span className="part"><Mic />Voz · {from}</span>
        <Layers className="accent" />
        <span className="part"><AudioLines />Base · {song.name}</span>
      </div> : <>
        {draft.type === 'cut'
          ? <div className="cut-line" aria-hidden="true" />
          : <div className="window" style={{ left: `${windowLeft}%`, right: `${windowLeft}%` }} aria-hidden="true" />}
        <div className="ruler" aria-hidden="true">
          {barCount && Array.from({ length: barCount }, (_, i) => (
            <span key={i + 1} style={{ left: `${((i + 1.5) / (barCount + 2)) * 100}%` }}>{i + 1}</span>
          ))}
        </div>
        {([false, true] as const).map(incoming => {
          const loaded = incoming ? inWave : outWave
          const title = incoming ? `B · ${song.name}` : `A · ${from}`
          const waveD = loaded.state === 'ready'
            ? waveformPath(loaded.peaks, incoming ? x0 : 0, incoming ? 1000 : x1)
            : ''
          const gridLines = barCount
            ? Array.from({ length: barCount - 1 }, (_, i) => `M${(x0 + ((x1 - x0) * (i + 1)) / barCount).toFixed(1)} 0v100`).join('')
            : ''
          return <div key={incoming ? 'in' : 'out'} className="lane">
            <svg viewBox="0 0 1000 100" preserveAspectRatio="none" aria-hidden="true">
              {waveD && <path className="waveform" data-wave={incoming ? 'b' : 'a'} d={waveD}
                stroke="var(--track-sky)" strokeOpacity="0.42" strokeWidth="2" vectorEffect="non-scaling-stroke" />}
              {gridLines && <path d={gridLines} stroke="var(--border-control)" strokeOpacity="0.55" vectorEffect="non-scaling-stroke" />}
              <path d={curvePath(draft.type, 'volume', incoming, draft.beats, x0, x1)}
                stroke={curveStyle.volume.color} strokeWidth="3" strokeLinecap="round"
                vectorEffect="non-scaling-stroke" fill="none" />
              {showBass && <path d={curvePath(draft.type, 'bass', incoming, draft.beats, x0, x1)}
                stroke={curveStyle.bass.color} strokeDasharray={curveStyle.bass.dash} strokeWidth="3" strokeLinecap="round"
                vectorEffect="non-scaling-stroke" fill="none" />}
            </svg>
            <strong>{title}</strong>
          </div>
        })}
      </>}
    </div>

    {!isMashup && <div className="chart-legend" aria-hidden="true">
      <span className="legend-volume">Volume</span>
      {showBass && <span className="legend-bass">Graves (equalização)</span>}
    </div>}

    <div className="editor-settings">
      <div className="setting">
        <label htmlFor={typeId}>Tipo<small>{isMashup ? mashupChoice.help : transitions[draft.type].help}</small></label>
        <select ref={typeSelect} id={typeId} value={isMashup ? 'mashup' : draft.type}
          aria-describedby={blockedNotes.length ? blockedId : undefined}
          onChange={event => pickType(event.target.value as ChoiceType)}>
          {types.map(type => (
            <option key={type} value={type} disabled={!!choices[type].blocked}>
              {transitions[type].name}{choices[type].blocked ? ' (indisponível)' : ''}
            </option>
          ))}
          {mashup && <option value="mashup" disabled={!!mashup.blocked}>
            {mashupChoice.name}{mashup.blocked ? ' (indisponível)' : ''}
          </option>}
        </select>
        {blockedNotes.length > 0 && <small id={blockedId} className="editor-note">{blockedNotes.join(' · ')}</small>}
      </div>

      <div className="setting">
        <label htmlFor={durationId}>Duração<small>{durationHint}</small></label>
        <select id={durationId} value={currentDuration ? String(currentDuration.beats) : ''}
          disabled={durations.length === 0}
          aria-describedby={durationNote ? reasonId : undefined}
          onChange={event => pickDuration(Number(event.target.value))}>
          {durations.length === 0
            ? <option value="">{isMashup ? 'Mashup' : 'Sem duração'}</option>
            : durations.map(d => (
              <option key={d.beats} value={String(d.beats)}>
                {formatDurationOption(draft.type, d)}
              </option>
            ))}
        </select>
        {durationNote && <small id={reasonId} className="editor-note">{durationNote}</small>}
      </div>
    </div>

    <div className="editor-footer">
      <small className="editor-status">{statusText}</small>
      <button type="button" onClick={() => act({ type: 'cancelTransition' })}>Fechar</button>
      <button type="button" className="save-transition" aria-label="Salvar transição"
        disabled={!canSave} aria-disabled={!canSave || undefined}
        onClick={() => { if (canSave) act(applyDraft(editor, isMashup ? 'mashup' : draft)) }}>
        Salvar
      </button>
    </div>

    {suggestion && Suggested && <div className="offer" role="group" aria-label="Sugestão de transição">
      <SuggestionKind kind="transition" /><Suggested />
      <div className="grow"><strong>{transitions[suggestion.transition.type].name}
        {suggestion.transition.seconds > 0 && ` · ${suggestion.transition.seconds} s`}</strong> <small>{suggestion.reason}</small></div>
      <IconButton icon={Check} name={'Aceitar' + (tabKey ? ' · Tab' : '')} tip="Aceitar a sugestão" {...answer('acceptSuggestion')}>
        {tabKey && <kbd>Tab</kbd>}</IconButton>
      <IconButton icon={X} name={'Dispensar' + (keys ? ' · Esc' : '')} tip="Dispensar a sugestão" {...answer('dismissSuggestion')}>
        {keys && <kbd>Esc</kbd>}</IconButton>
    </div>}
  </section>
}
