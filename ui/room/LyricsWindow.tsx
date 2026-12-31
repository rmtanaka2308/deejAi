import { AudioLines, Disc3, Pause, Play, SkipBack, SkipForward } from 'lucide-react'
import { useEffect, useRef, useState } from 'react'
import { createBars, type Levels } from './bars'
import { LyricsPanel, type MashupLyrics } from './LyricsPanel'
import type { LyricsSong } from './lyrics'
import { clock } from './texts'
import './room.css'

type CoverCard = { id: string, name: string, artist?: string, coverUrl?: string, color: string, color2?: string }
type BarSound = { id: string, color: string, color2?: string }

export type LiveLyricsState = {
  position?: number
  duration?: number
  song?: LyricsSong
  fileTime?: number
  accentColor?: string
  mashup?: MashupLyrics
  playing?: boolean
  left?: CoverCard
  right?: CoverCard
  barSong?: BarSound
  barNext?: BarSound
  barPart?: number
}

type Action = 'previous' | 'play' | 'pause' | 'next'

function SongTile({ item, label, current }: { item?: CoverCard, label: string, current?: boolean }) {
  if (!item) return current ? <h1 className="lw-cover-name">Letras</h1> : null
  const Name = current ? 'h1' : 'strong'
  return <div className={current ? 'lw-song' : 'lw-song lw-next'}>
    <div className="lw-cover-box">
      {item.coverUrl ? <img src={item.coverUrl} alt="" /> : <Disc3 aria-hidden="true" style={{ color: item.color }} />}
    </div>
    <div className="lw-info">
      <span className="lw-label" style={{ color: current ? item.color : undefined }}>
        {current && <AudioLines aria-hidden="true" />}{label}
      </span>
      <Name className="lw-cover-name">{item.name}</Name>
      {item.artist && <span className="lw-artist">{item.artist}</span>}
    </div>
  </div>
}

export function LyricsHeader({ live, send }: { live: LiveLyricsState, send: (action: Action) => void }) {
  const current = live.mashup ? 'Voz' : live.playing ? 'Tocando' : 'Em pausa'
  const next = live.mashup ? 'Base' : live.barNext ? 'Entrando' : 'A seguir'
  return <header className="lw-topbar">
    <SongTile item={live.left} label={current} current />
    <div className="lw-controls" role="group" aria-label="Controles de reprodução">
      <button type="button" className="lw-ctrl" aria-label="Voltar ao começo" onClick={() => send('previous')}>
        <SkipBack aria-hidden="true" />
      </button>
      <button type="button" className="lw-ctrl primary" aria-label={live.playing ? 'Pausar' : 'Tocar'}
        onClick={() => send(live.playing ? 'pause' : 'play')}>
        {live.playing ? <Pause aria-hidden="true" /> : <Play aria-hidden="true" />}
      </button>
      <button type="button" className="lw-ctrl" aria-label="Próxima" onClick={() => send('next')}>
        <SkipForward aria-hidden="true" />
      </button>
    </div>
    <SongTile item={live.right} label={next} />
  </header>
}

export function LyricsWindow() {
  const [live, setLive] = useState<LiveLyricsState>({})
  const channelRef = useRef<BroadcastChannel | null>(null)
  const canvasRef = useRef<HTMLCanvasElement>(null)
  const barsRef = useRef<ReturnType<typeof createBars>>(undefined)
  const levelsRef = useRef(new Map<string, Levels>())

  useEffect(() => {
    if (typeof BroadcastChannel === 'undefined') return
    const ch = new BroadcastChannel('deejai.lyrics.live')
    channelRef.current = ch
    ch.onmessage = event => {
      if (event.data?.type === 'state') {
        const { type: _, ...rest } = event.data as LiveLyricsState & { type: string }
        setLive(rest)
      } else if (event.data?.type === 'levels') {
        levelsRef.current.clear()
        if (event.data.songId && Array.isArray(event.data.main))
          levelsRef.current.set(event.data.songId, new Float32Array(event.data.main))
        if (event.data.nextId && Array.isArray(event.data.next))
          levelsRef.current.set(event.data.nextId, new Float32Array(event.data.next))
      }
    }
    ch.postMessage({ type: 'hello' })
    const onUnload = () => ch.postMessage({ type: 'bye' })
    window.addEventListener('beforeunload', onUnload)
    return () => {
      window.removeEventListener('beforeunload', onUnload)
      ch.postMessage({ type: 'bye' })
      ch.close()
      channelRef.current = null
    }
  }, [])

  const hasSound = !!live.barSong
  useEffect(() => {
    if (!hasSound || !canvasRef.current) return
    const made = barsRef.current = createBars(canvasRef.current)
    return () => {
      made.stop()
      barsRef.current = undefined
    }
  }, [hasSound])

  useEffect(() => {
    if (!barsRef.current || !live.barSong) return
    barsRef.current.show({
      playing: !!live.playing,
      song: live.barSong,
      next: live.barNext,
      part: live.barPart ?? 0,
      progress: live.duration ? Math.min(1, (live.position ?? 0) / live.duration) : 0,
      levels: id => levelsRef.current.get(id),
    })
  }, [live])

  const send = (action: Action) => channelRef.current?.postMessage({ type: 'act', action })
  return <div className="lyrics-window">
    <LyricsHeader live={live} send={send} />
    <LyricsPanel song={live.song} fileTime={live.fileTime} accentColor={live.accentColor} mashup={live.mashup}
      standalone onClose={() => window.close()} />
    <footer className="lw-bars" hidden={!live.barSong}>
      <span>{clock(live.position ?? 0)}</span>
      <canvas ref={canvasRef} aria-hidden="true" />
      <span>{live.duration ? clock(live.duration) : '–:––'}</span>
    </footer>
  </div>
}
