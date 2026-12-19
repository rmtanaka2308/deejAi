import { getNativeFunction } from '@juce-framework/webview'
import { createClient, newId, type Transport } from './commands'

export const nativeTransport: Transport = {
  async send(text) {
    const result = await getNativeFunction('projectRequest')(text)
    if (typeof result !== 'string') throw new Error('O motor enviou uma resposta inválida.')
    return result
  },
  listen(receive) {
    const backend = window.__JUCE__.backend
    const handle = backend.addEventListener('projectChanged', text => {
      receive(typeof text === 'string' ? text : '')
    })
    return () => backend.removeEventListener(handle)
  },
}

export async function testCommands() {
  const client = createClient(nativeTransport)
  const initial = await client.read()
  if (!initial.ok) return false
  if (initial.revision === 4) {
    const group = await client.group('Teste', [{ kind: 'set_project_tempo', bpm: 130 }])
    if (!group.ok || !(await client.undo()).ok || !(await client.undo()).ok) return false
    const restored = await client.read()
    return restored.ok && restored.project?.master.volumeDb === 0 && !restored.canUndo
  }
  const invalid = await client.execute({ kind: 'set_pan', targetId: newId(), pan: 2 })
  if (invalid.ok || invalid.error.path !== 'command.pan' || invalid.revision !== 0) return false
  const id = newId()
  let baseline!: () => void
  const ready = new Promise<void>(resolve => { baseline = resolve })
  let stop = () => {}
  const changed = new Promise<boolean>((resolve, reject) => {
    stop = client.subscribe(event => {
      if (event.project && event.revision === 0) baseline()
      if (event.revision === 1) resolve(event.projectId === initial.project?.id && event.canUndo)
    }, reject)
  })
  // Check the native event itself even if a DOM visibility refresh wins the race.
  let detach = () => {}
  const delivered = new Promise<boolean>((resolve, reject) => {
    detach = nativeTransport.listen(text => {
      try {
        const event = JSON.parse(text)
        if (event.revision === 1) resolve(event.affectedIds.includes(id) && event.canUndo)
      } catch (error) { reject(error) }
    })
  })
  try {
    await Promise.race([ready, changed])
    const added = await client.execute({ kind: 'add_track', id, name: 'Teste' })
    if (!added.ok || !added.canUndo || !(await changed) || !(await delivered)) return false
    const before = await client.read()
    const undone = await client.undo()
    const after = await client.read()
    if (!before.ok || before.project?.tracks[0]?.id !== id || !undone.ok || !undone.canRedo ||
        !after.ok || after.revision !== 2 || after.project?.tracks.length !== 0) return false
    if (!(await client.beginTransaction('Volume')).ok) return false
    for (const volumeDb of [-3, -6]) {
      if (!(await client.execute({ kind: 'set_volume', targetId: 'master', volumeDb })).ok) return false
    }
    return 'reload'
  } finally {
    stop()
    detach()
  }
}
