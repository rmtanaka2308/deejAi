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
      if (typeof text === 'string') receive(text)
    })
    return () => backend.removeEventListener(handle)
  },
}

export async function testCommands() {
  const client = createClient(nativeTransport)
  const invalid = await client.execute({ kind: 'set_pan', targetId: newId(), pan: 2 })
  if (invalid.ok || invalid.error.path !== 'command.pan' || invalid.revision !== 0) return false
  const id = newId()
  let stop = () => {}
  const changed = new Promise<boolean>((resolve, reject) => {
    stop = client.subscribe(event => {
      if (event.revision === 1) resolve(event.affectedIds.includes(id) && event.canUndo)
    }, reject)
  })
  try {
    const added = await client.execute({ kind: 'add_track', id, name: 'Teste' })
    if (!added.ok || !added.canUndo || !(await changed)) return false
    const before = await client.read()
    const undone = await client.undo()
    const after = await client.read()
    return before.ok && before.project?.tracks[0]?.id === id && undone.ok && undone.canRedo &&
      after.ok && after.revision === 2 && after.project?.tracks.length === 0
  } finally {
    stop()
  }
}
