// The page of the self-test program (app/tests/SelfTest.cpp). It connects like the app and sends the commands itself.
import { useEffect, useState } from 'react'
import { createRoot } from 'react-dom/client'
import { LiveRoom } from '../room/LiveRoom'
import { Status } from '../Status'
import { useConnection } from '../useConnection'
import { testAppChat } from './testAppChat'
import { testProjects } from './testProjects'
import { testClosing } from './testClosing'
import { testCommands } from './testCommands'
import { testScreen, type ScreenPart } from './testScreen'
import { testAppVolume } from './testVolume'
import '../app.css'

function SelfTest() {
  const { version, status, error } = useConnection()
  const [commandsOk, setCommandsOk] = useState<boolean>()
  const [screen, setScreen] = useState<string[]>([])

  useEffect(() => {
    if (version) window.__JUCE__.backend.emitEvent('versionRead', {})
  }, [version])

  useEffect(() => {
    if (!version || !status) return
    void testCommands().then(async result => {
      if (result === 'reload') return window.location.reload()
      const { screenTests: [part] } = window.__JUCE__.initialisationData as unknown as { screenTests: [ScreenPart] }
      setScreen(result ? await testScreen(name => window.__JUCE__.backend.emitEvent('screenTest', name), part) : [])
      setCommandsOk(result)
    }).catch(() => setCommandsOk(false))
  }, [version, status])

  // At last, the screen of the app opens on the same engine. Without its first words, the program runs out of time.
  useEffect(() => {
    if (commandsOk === undefined) return
    const look = setInterval(() => {
      if (commandsOk && !document.body.innerText.includes('Comece com suas músicas')) return
      clearInterval(look)
      const tell = (problems: string[]) =>
        window.__JUCE__.backend.emitEvent('interfaceReady', { version, status, commandsOk, screen: problems })
      const projects = async () => {
        const { screenTests: [part] } = window.__JUCE__.initialisationData as unknown as { screenTests: [ScreenPart] }
        const volume = part === 'player' ? await testAppVolume() : undefined
        const talk = part === 'chat' ? await testAppChat() : undefined
        await testProjects()
        await talk?.inTheNextProject()
        const lost = await volume?.inTheNextProject()
        await testClosing()
        return [...screen, ...volume?.wrong ?? [], ...lost ?? []]
      }
      if (commandsOk) projects()
        .then(tell, error => tell([...screen, `projects or closing - stopped by ${error}`]))
      else tell(screen)
    }, 20)
    return () => clearInterval(look)
  }, [commandsOk, screen])

  return <>
    <h1>deejAi</h1>
    <Status version={version} status={status} error={error} />
    {commandsOk && <LiveRoom />}
  </>
}

createRoot(document.getElementById('root')!).render(<SelfTest />)
