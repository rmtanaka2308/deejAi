import { createRoot } from 'react-dom/client'
import { LiveRoom } from './room/LiveRoom'
import { LyricsWindow } from './room/LyricsWindow'
import { Status } from './Status'
import { useConnection } from './useConnection'
import './app.css'

function App() {
  if (new URLSearchParams(window.location.search).get('view') === 'lyrics') return <LyricsWindow />
  const { version, error } = useConnection()
  return version ? <LiveRoom /> : <Status version="" status="" error={error} />
}

createRoot(document.getElementById('root')!).render(<App />)
