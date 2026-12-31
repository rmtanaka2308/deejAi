import { ExternalLink, X } from 'lucide-react'
import { useEffect, useMemo, useRef, useState, type CSSProperties } from 'react'
import {
  activeLineIndex,
  fetchLyrics,
  isLyricsEnabled,
  setLyricsEnabled,
  type LyricLine,
  type LyricsResult,
  type LyricsSong,
} from './lyrics'

export type MashupLyrics = {
  voice: LyricsSong
  base: LyricsSong
  voiceColor?: string
  baseColor?: string
  voiceStart: number
  voiceEnd: number
}

type Props = {
  song?: LyricsSong
  fileTime?: number
  accentColor?: string
  mashup?: MashupLyrics
  standalone?: boolean
  onPopout?: () => void
  onClose: () => void
}

type DisplayLine = LyricLine & { part: 'single' | 'voice' | 'base', color?: string }

function sliceVoiceLines(lines: LyricLine[], start: number, end: number): LyricLine[] {
  const window = lines.filter(line => line.time >= Math.max(0, start - 4) && line.time <= end + 2)
  return window.length ? window : lines
}

export function LyricsPanel({ song, fileTime, accentColor, mashup, standalone, onPopout, onClose }: Props) {
  const [enabled, setEnabled] = useState(() => isLyricsEnabled())
  const [loading, setLoading] = useState(false)
  const [result, setResult] = useState<LyricsResult | null>(null)
  const [baseResult, setBaseResult] = useState<LyricsResult | null>(null)
  const [attempt, setAttempt] = useState(0)
  const activeRef = useRef<HTMLLIElement>(null)

  const primary = mashup ? mashup.voice : song
  const songId = primary?.id
  const songName = primary?.name
  const songArtist = primary?.artist
  const songSeconds = primary?.seconds

  const baseId = mashup?.base.id
  const baseName = mashup?.base.name
  const baseArtist = mashup?.base.artist
  const baseSeconds = mashup?.base.seconds

  useEffect(() => {
    if (!enabled || !songId || !songName) {
      setLoading(false)
      setResult(null)
      setBaseResult(null)
      return
    }
    const controller = new AbortController()
    setLoading(true)
    setResult(null)
    setBaseResult(null)
    const primaryReq = fetchLyrics(
      { id: songId, name: songName, artist: songArtist, seconds: songSeconds },
      { signal: controller.signal },
    )
    const baseReq = baseId && baseName
      ? fetchLyrics({ id: baseId, name: baseName, artist: baseArtist, seconds: baseSeconds }, { signal: controller.signal })
      : Promise.resolve(null)

    Promise.all([primaryReq, baseReq]).then(
      ([next, nextBase]) => {
        if (!controller.signal.aborted) {
          setResult(next)
          setBaseResult(nextBase)
          setLoading(false)
        }
      },
      () => {
        if (!controller.signal.aborted) {
          setLoading(false)
        }
      },
    )
    return () => controller.abort()
  }, [enabled, songId, songName, songArtist, songSeconds, baseId, baseName, baseArtist, baseSeconds, attempt])

  const combined = useMemo<DisplayLine[] | null>(() => {
    if (!mashup) {
      if (result?.status !== 'synced') return null
      return result.lines.map(line => ({ ...line, part: 'single' as const, color: accentColor }))
    }
    const lines: DisplayLine[] = []
    if (result?.status === 'synced') {
      for (const line of sliceVoiceLines(result.lines, mashup.voiceStart, mashup.voiceEnd))
        lines.push({ ...line, part: 'voice', color: mashup.voiceColor })
    } else if (result?.status === 'plain') {
      for (const text of result.text.split(/\r?\n/).map(s => s.trim()).filter(Boolean))
        lines.push({ time: mashup.voiceStart, text, part: 'voice', color: mashup.voiceColor })
    }
    if (baseResult?.status === 'synced') {
      for (const line of baseResult.lines)
        lines.push({ ...line, part: 'base', color: mashup.baseColor })
    } else if (baseResult?.status === 'plain') {
      for (const text of baseResult.text.split(/\r?\n/).map(s => s.trim()).filter(Boolean))
        lines.push({ time: 0, text, part: 'base', color: mashup.baseColor })
    }
    return lines.length ? lines : null
  }, [mashup, result, baseResult, accentColor])

  const active = useMemo(() => {
    if (!combined) return -1
    if (!mashup) return activeLineIndex(combined, fileTime ?? 0)
    const voiceLines = combined.filter(l => l.part === 'voice')
    if (!voiceLines.length) return -1
    return activeLineIndex(voiceLines, fileTime ?? mashup.voiceStart)
  }, [combined, mashup, fileTime])

  useEffect(() => {
    if (active >= 0) {
      activeRef.current?.scrollIntoView?.({ behavior: 'auto', block: 'center' })
    }
  }, [active, songId])

  function enable() {
    setLyricsEnabled(true)
    setEnabled(true)
  }

  function disable() {
    setLyricsEnabled(false)
    setEnabled(false)
    setResult(null)
    setBaseResult(null)
    setLoading(false)
  }

  const panelStyle = (accentColor ? { '--lyrics-accent': accentColor } : undefined) as CSSProperties | undefined
  const subtitle = mashup ? `${mashup.voice.name} → ${mashup.base.name}` : song?.name

  return <aside className={standalone ? 'lyrics-panel standalone' : 'lyrics-panel'} aria-label="Letras" style={panelStyle}>
    <div className="lyrics-header">
      <div className="lyrics-title">
        <h2>Letras</h2>
        {enabled && subtitle && <span className="lyrics-song">{subtitle}</span>}
      </div>
      <div className="lyrics-actions">
        {enabled && <button type="button" onClick={disable}>Desligar</button>}
        {!standalone && onPopout && <button type="button" className="icon" aria-label="Abrir letras em janela separada" title="Abrir em janela separada" onClick={onPopout}>
          <ExternalLink size={16} aria-hidden="true" />
        </button>}
        {!standalone && <button type="button" className="icon" aria-label="Fechar letras" onClick={onClose}>
          <X size={16} aria-hidden="true" />
        </button>}
      </div>
    </div>
    <div className="lyrics-body">
      {!enabled ? <div className="lyrics-consent">
        <p>Para buscar letras no LRCLIB, enviamos título, artista e duração da música.</p>
        <button type="button" className="primary" onClick={enable}>Ativar letras</button>
      </div>
        : !primary ? <div className="lyrics-empty">Toque uma música para ver a letra.</div>
        : loading ? <div className="lyrics-empty">Buscando letra…</div>
        : combined ? <ol className="lyrics-lines">
          {combined.map((line, index) => {
            const isActive = index === active
            const startsBase = line.part === 'base' && index > 0 && combined[index - 1].part === 'voice'
            return <li
              key={`${line.part}-${line.time}-${index}`}
              ref={isActive ? activeRef : undefined}
              className={(isActive ? 'lyrics-line active' : 'lyrics-line') + (startsBase ? ' lyrics-next-song' : '')}
              style={isActive && line.color && (!standalone || mashup) ? { color: line.color } : undefined}
              aria-current={isActive ? 'true' : undefined}>
              {line.text}
            </li>
          })}
        </ol>
        : result?.status === 'plain' ? <div className="lyrics-plain">{result.text}</div>
        : result?.status === 'error' ? <div className="lyrics-empty">
          <p>{result.message}</p>
          <button type="button" onClick={() => setAttempt(count => count + 1)}>Tentar de novo</button>
        </div>
        : result?.status === 'none' ? <div className="lyrics-empty">Letra não encontrada para esta música.</div>
        : null}
    </div>
  </aside>
}
