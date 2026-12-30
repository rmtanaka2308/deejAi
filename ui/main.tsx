import { Disc3, Pause, Play, SkipBack, SkipForward } from 'lucide-react'
import { useEffect, useRef, useState } from 'react'
import { createRoot } from 'react-dom/client'
import { createBars, type Levels } from './room/bars'
import { LiveRoom } from './room/LiveRoom'
import { LyricsPanel, type MashupLyrics } from './room/LyricsPanel'
import type { LyricsSong } from './room/lyrics'
import { Status } from './Status'
import { useConnection } from './useConnection'
import './app.css'
import './room/room.css'

type CoverCard = { id: string, name: string, artist?: string, coverUrl?: string, color: string, color2?: string }
type BarSound = { id: string, color: string, color2?: string }

type LiveLyricsState = {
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

function SongTile({ item, label }: { item?: CoverCard, label: string }) {
  if (!item) return <div className="lw-side" aria-hidden="true" />
  return <div className="lw-side" aria-label={`${label}: ${item.name}`}>
    <div className="lw-cover-box" style={{ borderColor: item.color }}>
      {item.coverUrl
        ? <img src={item.coverUrl} alt="" aria-hidden="true" />
        : <Disc3 aria-hidden="true" style={{ color: item.color }} />}
    </div>
    <span className="lw-cover-name" style={{ color: item.color }}>{item.name}</span>
    {item.artist && <span className="lw-cover-artist">{item.artist}</span>}
  </div>
}

function LyricsWindow() {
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

  useEffect(() => {
    if (!canvasRef.current) return
    const made = barsRef.current = createBars(canvasRef.current)
    return () => made.stop()
  }, [])

  useEffect(() => {
    if (!barsRef.current || !live.barSong) return
    barsRef.current.show({
      playing: !!live.playing,
      song: live.barSong,
      next: live.barNext,
      part: live.barPart ?? 0,
      levels: id => levelsRef.current.get(id),
    })
  }, [live.playing, live.barSong, live.barNext, live.barPart])

  const send = (action: 'previous' | 'play' | 'pause' | 'next') => {
    channelRef.current?.postMessage({ type: 'act', action })
  }

  const title = live.mashup
    ? `${live.mashup.voice.name} → ${live.mashup.base.name}`
    : live.song?.name ?? 'deejAi — Letras'

  return <div className="lyrics-window">
    <header className="lw-topbar">
      <h1 className="lw-title">{title}</h1>
    </header>
    <div className="lw-stage">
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
      <div className="lw-grid">
        <SongTile item={live.left} label="Tocando" />
        <div className="lw-center">
          <LyricsPanel song={live.song} fileTime={live.fileTime} accentColor={live.accentColor} mashup={live.mashup}
            standalone onClose={() => window.close()} />
        </div>
        <SongTile item={live.right} label="A seguir" />
      </div>
    </div>
    <footer className="lw-bars" aria-hidden="true">
      <canvas ref={canvasRef} />
    </footer>
  </div>
}

function App() {
  if (new URLSearchParams(window.location.search).get('view') === 'lyrics') return <LyricsWindow />
  const { version, error } = useConnection()
  return version ? <LiveRoom /> : <Status version="" status="" error={error} />
}

createRoot(document.getElementById('root')!).render(<App />)
