import { X } from 'lucide-react'
import { useEffect, useRef, useState } from 'react'
import {
  activeLineIndex,
  fetchLyrics,
  isLyricsEnabled,
  setLyricsEnabled,
  type LyricsResult,
  type LyricsSong,
} from './lyrics'

type Props = {
  song?: LyricsSong
  fileTime?: number
  onClose: () => void
}

export function LyricsPanel({ song, fileTime, onClose }: Props) {
  const [enabled, setEnabled] = useState(() => isLyricsEnabled())
  const [loading, setLoading] = useState(false)
  const [result, setResult] = useState<LyricsResult | null>(null)
  const [attempt, setAttempt] = useState(0)
  const activeRef = useRef<HTMLLIElement>(null)

  const songId = song?.id
  const songName = song?.name
  const songArtist = song?.artist
  const songSeconds = song?.seconds

  useEffect(() => {
    if (!enabled || !songId || !songName) {
      setLoading(false)
      setResult(null)
      return
    }
    const controller = new AbortController()
    setLoading(true)
    setResult(null)
    fetchLyrics(
      { id: songId, name: songName, artist: songArtist, seconds: songSeconds },
      { signal: controller.signal },
    ).then(
      next => {
        if (!controller.signal.aborted) {
          setResult(next)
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
  }, [enabled, songId, songName, songArtist, songSeconds, attempt])

  const active = result?.status === 'synced' ? activeLineIndex(result.lines, fileTime ?? 0) : -1

  useEffect(() => {
    if (active >= 0) {
      activeRef.current?.scrollIntoView?.({ behavior: 'smooth', block: 'center' })
    }
  }, [active])

  function enable() {
    setLyricsEnabled(true)
    setEnabled(true)
  }

  function disable() {
    setLyricsEnabled(false)
    setEnabled(false)
    setResult(null)
    setLoading(false)
  }

  return <aside className="lyrics-panel" aria-label="Letras">
    <div className="lyrics-header">
      <div className="lyrics-title">
        <h2>Letras</h2>
        {enabled && song && <span className="lyrics-song">{song.name}</span>}
      </div>
      <div className="lyrics-actions">
        {enabled && <button type="button" onClick={disable}>Desligar</button>}
        <button type="button" aria-label="Fechar letras" onClick={onClose}>
          <X size={16} aria-hidden="true" />
        </button>
      </div>
    </div>
    <div className="lyrics-body">
      {!enabled ? <div className="lyrics-consent">
        <p>Para buscar letras no LRCLIB, enviamos título, artista e duração da música.</p>
        <button type="button" onClick={enable}>Ativar letras</button>
      </div>
        : !song ? <div className="lyrics-empty">Toque uma música para ver a letra.</div>
        : loading ? <div className="lyrics-empty">Buscando letra…</div>
        : result?.status === 'synced' ? <ol className="lyrics-lines">
          {result.lines.map((line, index) => {
            const isActive = index === active
            return <li
              key={`${line.time}-${index}`}
              ref={isActive ? activeRef : undefined}
              className={isActive ? 'lyrics-line active' : 'lyrics-line'}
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
