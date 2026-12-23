import { useEffect, useState } from 'react'
import { createRoot } from 'react-dom/client'
import { getNativeFunction } from '@juce-framework/webview'
import { listenForStatus, requestVersion } from './bridge'
import { Status } from './Status'
import { BenchmarkConfig, TimelineBenchmarkApp } from './benchmark/TimelineBenchmarkApp'
import { nativeTransport, testCommands } from './commandTransport'
import { createClient } from './commands'
import { createPlayer } from './player'
import { PlayerScreen } from './PlayerScreen'
import './app.css'

function App() {
  const [player] = useState(() => createPlayer(createClient(nativeTransport)))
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
    if (!version || !status) return
    const { backend, initialisationData } = window.__JUCE__
    const data = initialisationData as typeof initialisationData & { selfTest?: boolean[] }
    if (data.selfTest?.[0]) {
      const finish = (commandsOk: boolean) => backend.emitEvent('interfaceReady', { version, status, commandsOk })
      void testCommands().then(result => {
        if (result === 'reload') window.location.reload()
        else finish(result)
      }).catch(() => finish(false))
    } else backend.emitEvent('interfaceReady', { version, status })
  }, [version, status])

  const selfTest = (window.__JUCE__?.initialisationData as { selfTest?: boolean[] })?.selfTest?.[0]
  return <>
    <h1>deejAi</h1>
    {!selfTest && <PlayerScreen player={player} />}
    <Status version={version} status={selfTest ? status : ''} error={error} />
  </>
}

const root = createRoot(document.getElementById('root')!)
const functions = window.__JUCE__?.initialisationData.__juce__functions ?? []

if (functions.includes('getBenchmarkConfig')) {
  getNativeFunction('getBenchmarkConfig')()
    .then(config => {
      const parsed = config as BenchmarkConfig | null
      if (parsed?.enabled) {
        root.render(<TimelineBenchmarkApp config={parsed} />)
      } else {
        root.render(<App />)
      }
    })
    .catch(() => {
      root.render(<App />)
    })
} else {
  root.render(<App />)
}
