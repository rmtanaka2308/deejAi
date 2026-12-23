// The page of the self-test program (app/tests/SelfTest.cpp). It connects like the app and sends the commands itself.
import { useEffect } from 'react'
import { createRoot } from 'react-dom/client'
import { Status } from '../Status'
import { useConnection } from '../useConnection'
import { testCommands } from './testCommands'
import '../app.css'

function SelfTest() {
  const { version, status, error } = useConnection()

  useEffect(() => {
    if (version) window.__JUCE__.backend.emitEvent('versionRead', {})
  }, [version])

  useEffect(() => {
    if (!version || !status) return
    const finish = (commandsOk: boolean) =>
      window.__JUCE__.backend.emitEvent('interfaceReady', { version, status, commandsOk })
    void testCommands().then(result => {
      if (result === 'reload') window.location.reload()
      else finish(result)
    }).catch(() => finish(false))
  }, [version, status])

  return <>
    <h1>deejAi</h1>
    <Status version={version} status={status} error={error} />
  </>
}

createRoot(document.getElementById('root')!).render(<SelfTest />)
