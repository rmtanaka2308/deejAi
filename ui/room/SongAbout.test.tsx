import { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { Room } from './Room'
import { scenes } from './scenes'
import { resetSongInfoForTests, SONG_INFO_ERROR_MESSAGE } from './songInfo'
import { SongAbout } from './SongAbout'
import type { RoomState } from './state'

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

function makeStorage(): Storage {
  const store = new Map<string, string>()
  return {
    get length() { return store.size },
    clear() { store.clear() },
    getItem(key: string) { return store.has(key) ? store.get(key)! : null },
    key(index: number) { return Array.from(store.keys())[index] ?? null },
    removeItem(key: string) { store.delete(key) },
    setItem(key: string, value: string) { store.set(key, String(value)) },
  }
}

function jsonResponse(body: unknown, status = 200): Response {
  return {
    ok: status >= 200 && status < 300,
    status,
    headers: new Headers(),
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

function createFakeDom() {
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
    location: { origin: 'null' },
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

let unmount = () => {}

beforeEach(() => {
  vi.stubGlobal('localStorage', makeStorage())
  resetSongInfoForTests()
  made.length = 0
})

afterEach(() => {
  unmount()
  unmount = () => {}
  vi.useRealTimers()
  vi.unstubAllGlobals()
})

describe('SongAbout in Room', () => {
  it('opens from the Header button, pre-fills current song, does not auto-fetch, updates on next open, and closes on Esc', () => {
    const dom = createFakeDom()
    const fetchMock = vi.fn()
    vi.stubGlobal('fetch', fetchMock)

    const root = createRoot(dom.container)
    const renderRoom = (state: RoomState) => {
      made.length = 0
      act(() => root.render(<Room state={state} act={() => {}} />))
    }
    unmount = () => act(() => root.unmount())

    renderRoom(scenes.playing.state)

    // Dialog is closed initially.
    expect(made.some(({ props }) => props.role === 'dialog')).toBe(false)

    // Click "Sobre a música" button in Header.
    const openBtn = made.find(({ type, props }) => type === 'button' && props['aria-label'] === 'Sobre a música')
    expect(openBtn).toBeDefined()

    made.length = 0
    act(() => openBtn!.props.onClick())

    // Dialog is open, fields pre-filled with "Maré" / "Nina Sul", focus moved to input, no network call yet.
    expect(made.some(({ props }) => props.role === 'dialog')).toBe(true)
    const nameInput = made.find(({ type, props }) => type === 'input' && props.name === 'songName')
    const artistInput = made.find(({ type, props }) => type === 'input' && props.name === 'songArtist')
    expect(nameInput?.props.value).toBe('Maré')
    expect(artistInput?.props.value).toBe('Nina Sul')
    expect(dom.focusSpy).toHaveBeenCalledWith('INPUT')
    expect(fetchMock).not.toHaveBeenCalled()

    // Privacy notice is visible.
    const note = made.find(({ props }) => props.className === 'song-about-note')
    expect(words(note?.props.children)).toContain('MusicBrainz')

    // Press Escape to close.
    made.length = 0
    act(() => { dom.dispatchKeyDown('Escape') })
    expect(made.some(({ props }) => props.role === 'dialog')).toBe(false)

    // Switch current song while closed, then re-open: fields reflect the new current song.
    const nextState: RoomState = {
      ...scenes.playing.state,
      playback: {
        ...scenes.playing.state.playback!,
        song: { id: 'lume', name: 'Lume', artist: 'Caio Luz', bpm: 128 },
      },
    }
    renderRoom(nextState)
    const openBtn2 = made.find(({ type, props }) => type === 'button' && props['aria-label'] === 'Sobre a música')
    made.length = 0
    act(() => openBtn2!.props.onClick())

    const updatedName = made.find(({ type, props }) => type === 'input' && props.name === 'songName')
    const updatedArtist = made.find(({ type, props }) => type === 'input' && props.name === 'songArtist')
    expect(updatedName?.props.value).toBe('Lume')
    expect(updatedArtist?.props.value).toBe('Caio Luz')
    expect(fetchMock).not.toHaveBeenCalled()
  })

  it('pre-fills voice song when playback is a mashup bridge', () => {
    const dom = createFakeDom()
    const root = createRoot(dom.container)
    unmount = () => act(() => root.unmount())

    const bridgeState: RoomState = {
      ...scenes.playing.state,
      played: [{ id: 'v1', name: 'Maré', artist: 'Nina Sul', bpm: 120 }],
      playback: {
        state: 'playing',
        song: { id: 'bridge-1', name: 'Maré · Brisa' },
        position: 5,
        length: 24,
        bridge: { voice: 'Maré', base: 'Brisa' },
      },
    }

    made.length = 0
    act(() => root.render(<Room state={bridgeState} act={() => {}} />))
    const openBtn = made.find(({ type, props }) => type === 'button' && props['aria-label'] === 'Sobre a música')
    made.length = 0
    act(() => openBtn!.props.onClick())

    const nameInput = made.find(({ type, props }) => type === 'input' && props.name === 'songName')
    const artistInput = made.find(({ type, props }) => type === 'input' && props.name === 'songArtist')
    expect(nameInput?.props.value).toBe('Maré')
    expect(artistInput?.props.value).toBe('Nina Sul')
  })
})

describe('SongAbout search flow', () => {
  it('fetches only on clicking Pesquisar, renders genres/tags/vibe/album/link, and handles error + retry', async () => {
    vi.useFakeTimers()
    const dom = createFakeDom()
    const onClose = vi.fn()
    let failFirst = true

    const fakeFetch = vi.fn(async (url: string | URL | Request) => {
      const href = String(url)
      if (failFirst) return jsonResponse({}, 503)
      if (href.includes('/ws/2/recording/?query=')) {
        return jsonResponse({
          recordings: [{
            id: 'mbid-123',
            title: 'Maré',
            score: 100,
            'artist-credit': [{ name: 'Nina Sul' }],
          }],
        })
      }
      return jsonResponse({
        id: 'mbid-123',
        title: 'Maré',
        'first-release-date': '2022-03-15',
        'artist-credit': [{ name: 'Nina Sul' }],
        genres: [{ name: 'bossa nova', count: 5 }, { name: 'mpb', count: 3 }],
        tags: [{ name: 'praia', count: 2 }],
        releases: [{ id: 'rel-1', title: 'Fim de Tarde', status: 'Official', date: '2022-03-15' }],
      })
    })

    const root = createRoot(dom.container)
    unmount = () => act(() => root.unmount())

    made.length = 0
    act(() => root.render(
      <SongAbout
        song={{ name: 'Maré', artist: 'Nina Sul', bpm: 118 }}
        onClose={onClose}
        fetchImpl={fakeFetch as typeof fetch}
        retryWaits={[]}
      />,
    ))

    expect(fakeFetch).not.toHaveBeenCalled()

    // Submit form -> error state with "Tentar de novo".
    const form = made.find(({ type }) => type === 'form')
    expect(form).toBeDefined()

    await act(async () => {
      made.length = 0
      form!.props.onSubmit({ preventDefault() {} })
      await vi.runAllTimersAsync()
    })

    expect(fakeFetch).toHaveBeenCalledTimes(1)
    const errText = made.find(({ type, props }) => type === 'p' && props.className === 'error')
    expect(words(errText?.props.children)).toBe(SONG_INFO_ERROR_MESSAGE)
    const retryBtn = made.find(({ type, props }) => type === 'button' && words(props.children) === 'Tentar de novo')
    expect(retryBtn).toBeDefined()

    // Retry -> succeeds and renders genres, tags, vibe, album/year and MusicBrainz link.
    failFirst = false
    await act(async () => {
      made.length = 0
      retryBtn!.props.onClick()
      await vi.runAllTimersAsync()
    })

    const chips = made.filter(({ type, props }) => type === 'li' && String(props.className).includes('song-about-chip'))
    expect(chips.map(({ props }) => words(props.children))).toEqual(['Bossa nova', 'MPB', 'Praia'])

    const vibeBox = made.find(({ props }) => props.className === 'song-about-vibe')
    expect(words(vibeBox?.props.children)).toContain('moderada')
    expect(words(vibeBox?.props.children)).toContain('118 BPM')

    const metaBox = made.find(({ props }) => props.className === 'song-about-meta')
    expect(words(metaBox?.props.children)).toContain('Fim de Tarde')
    expect(words(metaBox?.props.children)).toContain('2022')

    const link = made.find(({ type }) => type === 'a')
    expect(link?.props.href).toBe('https://musicbrainz.org/recording/mbid-123')
    expect(link?.props.target).toBe('_blank')
    expect(link?.props.rel).toContain('noopener')

    // Escape calls onClose.
    act(() => { dom.dispatchKeyDown('Escape') })
    expect(onClose).toHaveBeenCalledTimes(1)
  })

  it('shows friendly empty message when MusicBrainz finds no recording', async () => {
    vi.useFakeTimers()
    const dom = createFakeDom()
    const fakeFetch = vi.fn(async () => jsonResponse({ recordings: [] }))

    const root = createRoot(dom.container)
    unmount = () => act(() => root.unmount())

    made.length = 0
    act(() => root.render(
      <SongAbout
        song={{ name: 'Desconhecida' }}
        onClose={() => {}}
        fetchImpl={fakeFetch as typeof fetch}
        retryWaits={[]}
      />,
    ))

    const form = made.find(({ type }) => type === 'form')
    await act(async () => {
      made.length = 0
      form!.props.onSubmit({ preventDefault() {} })
      await vi.runAllTimersAsync()
    })

    const message = made.find(({ props }) => props.className === 'song-about-message')
    expect(words(message?.props.children)).toContain('Nenhuma gravação encontrada')
  })
})
