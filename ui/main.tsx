import { useEffect, useState } from 'react'
import { createRoot } from 'react-dom/client'
import { listenForStatus, requestVersion } from './bridge'
import { Status } from './Status'
import './app.css'

function App() {
  const [version, setVersion] = useState('')
  const [status, setStatus] = useState('')
  const [error, setError] = useState('')

  useEffect(() => {
    const unsubscribe = listenForStatus(setStatus)
    requestVersion().then(setVersion).catch((reason: unknown) =>
      setError(reason instanceof Error ? reason.message : 'Falha ao conectar ao motor.'))
    return unsubscribe
  }, [])

  useEffect(() => {
    if (version && status) window.__JUCE__.backend.emitEvent('interfaceReady', { version, status })
  }, [version, status])

  return <>
    <h1>deejAi</h1>
    <Status version={version} status={status} error={error} />
  </>
}

createRoot(document.getElementById('root')!).render(<App />)
