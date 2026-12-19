import { afterEach, expect, it, vi } from 'vitest'
import { getNativeFunction } from '@juce-framework/webview'
import { bridgeUnavailable, listenForStatus, requestVersion } from './bridge'

vi.mock('@juce-framework/webview', () => ({ getNativeFunction: vi.fn() }))
afterEach(() => { vi.unstubAllGlobals(); vi.resetAllMocks() })

function installBackend() {
  const backend = { addEventListener: vi.fn(), removeEventListener: vi.fn() }
  vi.stubGlobal('window', { __JUCE__: { backend, initialisationData: { __juce__functions: ['getVersion'] } } })
  return backend
}

it('reads the native version and forwards a status event', async () => {
  const backend = installBackend()
  const onStatus = vi.fn()
  backend.addEventListener.mockReturnValue(['engineStatus', 1])
  const unsubscribe = listenForStatus(onStatus)
  vi.mocked(getNativeFunction).mockReturnValue(async () => '12.0.34')
  expect(await requestVersion()).toBe('12.0.34')
  expect(getNativeFunction).toHaveBeenCalledWith('getVersion')
  const [event, receive] = backend.addEventListener.mock.calls[0]
  expect(event).toBe('engineStatus')
  receive('Pronto')
  expect(onStatus).toHaveBeenCalledWith('Pronto')
  unsubscribe()
  expect(backend.removeEventListener).toHaveBeenCalledWith(['engineStatus', 1])
})

it('explains how to connect from an ordinary browser', async () => {
  vi.stubGlobal('window', {})
  await expect(requestVersion()).rejects.toThrow(bridgeUnavailable)
})

it('rejects a malformed native response', async () => {
  installBackend()
  vi.mocked(getNativeFunction).mockReturnValue(async () => null)
  await expect(requestVersion()).rejects.toThrow('versão inválida')
})
