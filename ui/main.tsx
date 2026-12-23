import { useState } from 'react'
import { createRoot } from 'react-dom/client'
import { Status } from './Status'
import { nativeTransport } from './commandTransport'
import { createClient } from './commands'
import { createPlayer } from './player'
import { PlayerScreen } from './PlayerScreen'
import { useConnection } from './useConnection'
import './app.css'

function App() {
  const [player] = useState(() => createPlayer(createClient(nativeTransport)))
  const { version, error } = useConnection()
  return <>
    <h1>deejAi</h1>
    <PlayerScreen player={player} />
    <Status version={version} status="" error={error} />
  </>
}

createRoot(document.getElementById('root')!).render(<App />)
