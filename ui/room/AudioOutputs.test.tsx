import { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import {
  fetchAudioState,
  playCueSlice,
  stopCue,
  updateAudioConfig,
  type AudioOutputsState,
} from './audioCue'
import { AudioOutputs } from './AudioOutputs'
import { Room } from './Room'
import { scenes } from './scenes'

vi.mock('./Tip', () => ({ Tip: () => null }))

type Made = { type: unknown, props: Record<string, any> }
const made = vi.hoisted(() => [] as Made[])
vi.mock('react/jsx-dev-runtime', async load => {
  const real = await load<{ jsxDEV: (...args: any[]) => unknown }>()
  return {
    ...real,
    jsxDEV(type: unknown, props: Made['props'], ...rest: unknown[]) {
      made.push({ type, props })
      return real.jsxDEV(type, props, ...rest)
    },
  }
})

function jsonResponse(body: unknown, status = 200): Response {
  return {
    ok: status >= 200 && status < 300,
    status,
    headers: new Headers({ 'content-type': 'application/json' }),
    json: async () => body,
  } as Response
}

function words(node: unknown): string {
  if (Array.isArray(node)) return node.map(words).join('')
  if (typeof node === 'string' || typeof node === 'number') return String(node)
  if (node && typeof node === 'object' && 'props' in node) {
    const props = (node as { props?: Record<string, unknown> }).props
    if (props && !props['aria-hidden']) return words(props.children)
  }
  return ''
}

function createFakeDom(origin = 'http://127.0.0.1:4321') {
  const windowListeners = new Map<string, Set<EventListener>>()
  const focusSpy = vi.fn()

  function addListener(type: string, fn: EventListener) {
    let set = windowListeners.get(type)
    if (!set) windowListeners.set(type, set = new Set())
    set.add(fn)
  }
  function removeListener(type: string, fn: EventListener) {
    windowListeners.get(type)?.delete(fn)
  }

  const element = (tagName: string): any => {
    const el: any = {
      nodeType: 1,
      tagName: tagName.toUpperCase(),
      ownerDocument: doc,
      style: {},
      options: [],
      addEventListener() {},
      removeEventListener() {},
      appendChild() {},
      insertBefore() {},
      removeChild() {},
      setAttribute() {},
      removeAttribute() {},
      getAttribute: () => null,
      closest: () => null,
      querySelector: () => null,
      querySelectorAll: () => [],
      contains: () => false,
      focus: () => {
        doc.activeElement = el
        focusSpy(el.tagName)
      },
    }
    return el
  }

  const doc: any = {
    nodeType: 9,
    activeElement: null,
    body: null,
    addEventListener() {},
    removeEventListener() {},
    createElement: element,
    createElementNS: (_ns: string, tagName: string) => element(tagName),
    createTextNode: (nodeValue: string) => ({ nodeValue }),
  }
  doc.body = element('BODY')

  vi.stubGlobal('IS_REACT_ACT_ENVIRONMENT', true)
  vi.stubGlobal('Element', class {})
  vi.stubGlobal('IntersectionObserver', class {
    observe() {}
    unobserve() {}
    disconnect() {}
  })
  vi.stubGlobal('document', doc)
  vi.stubGlobal('window', {
    HTMLIFrameElement: class {},
    addEventListener: addListener,
    removeEventListener: removeListener,
    location: { origin },
  })
  vi.stubGlobal('addEventListener', addListener)
  vi.stubGlobal('removeEventListener', removeListener)

  return {
    container: element('DIV') as Element,
    focusSpy,
    dispatchKeyDown(key: string) {
      const event = { key, defaultPrevented: false, preventDefault() { this.defaultPrevented = true }, stopPropagation() {} }
      for (const fn of [...(windowListeners.get('keydown') ?? [])]) {
        fn(event as unknown as Event)
      }
      return event
    },
  }
}

const baseAudioState: AudioOutputsState = {
  devices: ['Caixa Principal', 'Fone USB'],
  mainDevice: '',
  cueDevice: '',
  cueIdle: 'mirror',
  cueVolume: 0.8,
  cuePlaying: null,
}

let unmount = () => {}

beforeEach(() => {
  made.length = 0
})

afterEach(() => {
  unmount()
  unmount = () => {}
  vi.useRealTimers()
  vi.unstubAllGlobals()
})

describe('audioCue API wrappers', () => {
  it('returns null gracefully on 404, network failure, or malformed JSON', async () => {
    expect(await fetchAudioState({ fetchImpl: vi.fn(async () => jsonResponse({}, 404)) as typeof fetch })).toBeNull()
    expect(await fetchAudioState({ fetchImpl: vi.fn(async () => { throw new TypeError('offline') }) as typeof fetch })).toBeNull()
    expect(await fetchAudioState({ fetchImpl: vi.fn(async () => jsonResponse({ notDevices: true })) as typeof fetch })).toBeNull()
  })

  it('sends expected query params for config, cue play, and cue stop', async () => {
    const calls: string[] = []
    const fetchImpl = vi.fn(async (url: string | URL | Request) => {
      calls.push(String(url))
      return jsonResponse(baseAudioState)
    }) as typeof fetch

    await updateAudioConfig({ main: 'Caixa Principal', cue: 'Fone USB', idle: 'silent', vol: 0.65 }, { fetchImpl })
    await playCueSlice({ songId: 'mare', start: 12.5, end: 42.5, kind: 'voice' }, { fetchImpl })
    await stopCue({ fetchImpl })

    expect(calls[0]).toBe('/audio/config?main=Caixa+Principal&cue=Fone+USB&idle=silent&vol=0.65')
    expect(calls[1]).toBe('/audio/cue/play?songId=mare&start=12.5&end=42.5&kind=voice')
    expect(calls[2]).toBe('/audio/cue/stop')
  })
})

describe('AudioOutputs dialog', () => {
  it('selects devices, toggles mirror vs silent, adjusts headphone volume, and stops an active cue preview', async () => {
    const dom = createFakeDom()
    const onClose = vi.fn()
    let current: AudioOutputsState = {
      ...baseAudioState,
      cueDevice: 'Fone USB',
      cuePlaying: {
        songId: 'mare',
        kind: 'voice',
        label: 'Maré · trecho da voz',
        startSeconds: 15,
        endSeconds: 45,
        positionSeconds: 22,
      },
    }

    const requests: string[] = []
    const fakeFetch = vi.fn(async (url: string | URL | Request) => {
      const href = String(url)
      requests.push(href)
      if (href.startsWith('/audio/config')) {
        const params = new URL(href, 'http://localhost').searchParams
        if (params.has('main')) current = { ...current, mainDevice: params.get('main') ?? '' }
        if (params.has('cue')) current = { ...current, cueDevice: params.get('cue') ?? '' }
        if (params.has('idle')) current = { ...current, cueIdle: params.get('idle') === 'silent' ? 'silent' : 'mirror' }
        if (params.has('vol')) current = { ...current, cueVolume: Number(params.get('vol')) }
      } else if (href === '/audio/cue/stop') {
        current = { ...current, cuePlaying: null }
      }
      return jsonResponse(current)
    }) as typeof fetch

    const root = createRoot(dom.container)
    unmount = () => act(() => root.unmount())
    let renderedState: AudioOutputsState | null = current

    const renderDialog = () => {
      made.length = 0
      act(() => root.render(
        <AudioOutputs
          state={renderedState}
          onStateChange={next => { renderedState = next; renderDialog() }}
          onClose={onClose}
          fetchImpl={fakeFetch}
        />,
      ))
    }

    renderDialog()
    await act(async () => { await Promise.resolve() })

    // Live banner shows active cue preview and stops it on click.
    const banner = made.find(({ props }) => props.className === 'audio-outputs-banner')
    expect(banner).toBeDefined()
    expect(words(banner!.props.children)).toContain('Maré · trecho da voz')
    expect(words(banner!.props.children)).toContain('00:22')

    const stopBtn = made.find(({ type, props }) => type === 'button' && words(props.children).includes('Parar prévia'))
    expect(stopBtn).toBeDefined()
    await act(async () => { await stopBtn!.props.onClick() })
    expect(requests).toContain('/audio/cue/stop')
    expect(made.find(({ props }) => props.className === 'audio-outputs-banner')).toBeUndefined()

    // Select main device.
    const mainSelect = made.find(({ type, props }) => type === 'select' && props['aria-label'] === 'Saída principal (Pista)')
    expect(mainSelect).toBeDefined()
    await act(async () => { await mainSelect!.props.onChange({ target: { value: 'Caixa Principal' } }) })
    expect(requests).toContain('/audio/config?main=Caixa+Principal')

    // Adjust headphone volume slider (visible because cueDevice is set).
    const volSlider = made.find(({ type, props }) => type === 'input' && props['aria-label'] === 'Volume do fone')
    expect(volSlider).toBeDefined()
    expect(volSlider!.props.value).toBe(80)
    await act(async () => { await volSlider!.props.onChange({ target: { value: '50' } }) })
    expect(requests).toContain('/audio/config?vol=0.5')

    // Toggle mirror -> silent.
    const silentRadio = made.find(({ type, props }) => type === 'button' && props['aria-label'] === 'Ficar em silêncio')
    expect(silentRadio).toBeDefined()
    await act(async () => { await silentRadio!.props.onClick() })
    expect(requests).toContain('/audio/config?idle=silent')
    expect(renderedState?.cueIdle).toBe('silent')

    // Disable separate headphone -> hides volume slider.
    const cueSelect = made.find(({ type, props }) => type === 'select' && props['aria-label'] === 'Saída do fone (Pré-escuta)')
    await act(async () => { await cueSelect!.props.onChange({ target: { value: '' } }) })
    expect(requests).toContain('/audio/config?cue=')
    expect(made.find(({ type, props }) => type === 'input' && props['aria-label'] === 'Volume do fone')).toBeUndefined()

    // Escape closes dialog.
    act(() => { dom.dispatchKeyDown('Escape') })
    expect(onClose).toHaveBeenCalledTimes(1)
  })

  it('opens from the Header button in Room and offers quick headphone cue on ready Queue rows when cueDevice is active', async () => {
    const dom = createFakeDom('http://127.0.0.1:4321')
    let serverState: AudioOutputsState = {
      ...baseAudioState,
      cueDevice: 'Fone USB',
    }
    const calls: string[] = []
    vi.stubGlobal('fetch', vi.fn(async (url: string | URL | Request) => {
      const href = String(url)
      calls.push(href)
      if (href.startsWith('/audio/cue/play')) {
        const songId = new URL(href, 'http://localhost').searchParams.get('songId') ?? ''
        serverState = {
          ...serverState,
          cuePlaying: { songId, kind: 'song', label: songId, startSeconds: 0, endSeconds: 180, positionSeconds: 0 },
        }
      } else if (href === '/audio/cue/stop') {
        serverState = { ...serverState, cuePlaying: null }
      }
      return jsonResponse(serverState)
    }))

    const root = createRoot(dom.container)
    unmount = () => act(() => root.unmount())

    made.length = 0
    await act(async () => {
      root.render(<Room state={scenes.playing.state} act={() => {}} />)
      await Promise.resolve()
      await Promise.resolve()
    })

    const lastMade = (pred: (item: Made) => boolean) => [...made].reverse().find(pred)

    // Header button reflects active cue device and opens dialog.
    const headerBtn = lastMade(({ type, props }) => type === 'button' && String(props['aria-label'] ?? '').startsWith('Saídas de áudio'))
    expect(headerBtn).toBeDefined()
    expect(headerBtn!.props['aria-label']).toBe('Saídas de áudio · Fone ativo')

    // Ready queue row gets a quick headphone cue button.
    const cueRowBtn = lastMade(({ type, props }) => type === 'button' && props['aria-label'] === 'Pré-escutar Brisa no fone')
    expect(cueRowBtn).toBeDefined()
    await act(async () => {
      made.length = 0
      await cueRowBtn!.props.onClick()
    })
    expect(calls).toContain('/audio/cue/play?songId=brisa&kind=song')

    // Clicking the same row button again stops the cue preview.
    const stopRowBtn = lastMade(({ type, props }) => type === 'button' && props['aria-label'] === 'Parar pré-escuta de Brisa')
    expect(stopRowBtn).toBeDefined()
    await act(async () => {
      made.length = 0
      await stopRowBtn!.props.onClick()
    })
    expect(calls).toContain('/audio/cue/stop')

    // Clicking header button opens "Pista e Fone (Pré-escuta)" dialog, and Esc closes it.
    const reopenBtn = lastMade(({ type, props }) => type === 'button' && String(props['aria-label'] ?? '').startsWith('Saídas de áudio'))
    await act(async () => {
      made.length = 0
      reopenBtn!.props.onClick()
      await Promise.resolve()
    })
    expect(made.some(({ props }) => props.role === 'dialog')).toBe(true)

    act(() => {
      made.length = 0
      dom.dispatchKeyDown('Escape')
    })
    expect(made.some(({ props }) => props.role === 'dialog')).toBe(false)
  })
})
