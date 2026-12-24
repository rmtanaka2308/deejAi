import { createRoot } from 'react-dom/client'
import { LiveRoom } from './room/LiveRoom'
import { Status } from './Status'
import { useConnection } from './useConnection'
import './app.css'

function App() {
  const { version, error } = useConnection()
  return version ? <LiveRoom /> : <Status version="" status="" error={error} />
}

createRoot(document.getElementById('root')!).render(<App />)
