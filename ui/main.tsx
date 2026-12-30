import { useEffect, useState } from 'react'
import { createRoot } from 'react-dom/client'
import { LiveRoom } from './room/LiveRoom'
import { LyricsPanel, type MashupLyrics } from './room/LyricsPanel'
import type { LyricsSong } from './room/lyrics'
import { Status } from './Status'
import { useConnection } from './useConnection'
import './app.css'
import './room/room.css'

type LiveLyricsState = {
  song?: LyricsSong
  fileTime?: number
  accentColor?: string
  mashup?: MashupLyrics
}

function LyricsWindow() {
  const [live, setLive] = useState<LiveLyricsState>({})
  useEffect(() => {
    if (typeof BroadcastChannel === 'undefined') return
    const ch = new BroadcastChannel('deejai.lyrics.live')
    ch.onmessage = event => {
      if (event.data?.type === 'state') {
        const { song, fileTime, accentColor, mashup } = event.data as LiveLyricsState
        setLive({ song, fileTime, accentColor, mashup })
      }
    }
    ch.postMessage({ type: 'hello' })
    return () => ch.close()
  }, [])
  return <LyricsPanel {...live} standalone onClose={() => window.close()} />
}

function App() {
  if (new URLSearchParams(window.location.search).get('view') === 'lyrics') return <LyricsWindow />
  const { version, error } = useConnection()
  return version ? <LiveRoom /> : <Status version="" status="" error={error} />
}

createRoot(document.getElementById('root')!).render(<App />)
