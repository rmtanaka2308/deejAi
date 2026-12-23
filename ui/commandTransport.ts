import { getNativeFunction } from '@juce-framework/webview'
import type { Transport } from './commands'

export const nativeTransport: Transport = {
  async send(text) {
    const result = await getNativeFunction('projectRequest')(text)
    if (typeof result !== 'string') throw new Error('O motor enviou uma resposta inválida.')
    return result
  },
  listen(event, receive) {
    const backend = window.__JUCE__.backend
    const handle = backend.addEventListener(event, text => {
      receive(typeof text === 'string' ? text : '')
    })
    return () => backend.removeEventListener(handle)
  },
}
