import { getNativeFunction } from '@juce-framework/webview'

export const bridgeUnavailable = 'Abra o deejAi no aplicativo para conectar a interface ao motor.'

export async function requestVersion(): Promise<string> {
  if (!window.__JUCE__?.initialisationData.__juce__functions.includes('getVersion')) {
    throw new Error(bridgeUnavailable)
  }
  const version = await getNativeFunction('getVersion')()
  if (typeof version !== 'string' || !version) throw new Error('O motor enviou uma versão inválida.')
  return version
}

export function listenForStatus(onStatus: (status: string) => void) {
  const backend = window.__JUCE__.backend
  const handle = backend.addEventListener('engineStatus', payload => {
    if (typeof payload === 'string') onStatus(payload)
  })
  return () => backend.removeEventListener(handle)
}
