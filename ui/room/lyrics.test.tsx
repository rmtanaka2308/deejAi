import { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import {
  activeLineIndex,
  cleanMeta,
  fetchLyrics,
  isLyricsEnabled,
  parseLrc,
  resetLyricsRateLimitForTests,
  setLyricsEnabled,
  type LyricLine,
  type LyricsSong,
} from './lyrics'
import { LyricsPanel } from './LyricsPanel'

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

function jsonResponse(body: unknown, status = 200, headers?: Record<string, string>): Response {
  return {
    ok: status >= 200 && status < 300,
    status,
    headers: new Headers(headers),
    json: async () => body,
  } as Response
}

const events = { addEventListener() {}, removeEventListener() {} }
const element = (tagName: string): object => ({
  ...events,
  nodeType: 1,
  tagName,
  ownerDocument: page,
  style: {},
  appendChild() {},
  insertBefore() {},
  removeChild() {},
  setAttribute() {},
  removeAttribute() {},
  scrollIntoView: vi.fn(),
})
const page = {
  ...events,
  nodeType: 9,
  activeElement: null,
  createElement: element,
  createElementNS: (_ns: string, tagName: string) => element(tagName),
  createTextNode: (nodeValue: string) => ({ nodeValue }),
}

let unmount = () => {}

beforeEach(() => {
  vi.stubGlobal('localStorage', makeStorage())
  resetLyricsRateLimitForTests()
})

afterEach(() => {
  unmount()
  unmount = () => {}
  vi.useRealTimers()
  vi.unstubAllGlobals()
})

describe('cleanMeta', () => {
  it('strips release, video, and featuring tags and normalizes accents and spaces', () => {
    expect(cleanMeta('Horizonte Azul (Remastered 2011)')).toBe('Horizonte Azul')
    expect(cleanMeta('Noite Clara (Live at Estação)')).toBe('Noite Clara')
    expect(cleanMeta('Ritmo Novo (Official Music Video)')).toBe('Ritmo Novo')
    expect(cleanMeta('Pista Um (Lyrics)')).toBe('Pista Um')
    expect(cleanMeta('Pista Dois (Audio)')).toBe('Pista Dois')
    expect(cleanMeta('Batida Forte [feat. Convidado]')).toBe('Batida Forte')
    expect(cleanMeta('Batida Leve (feat. Outro Artista)')).toBe('Batida Leve')
    expect(cleanMeta('Som da Sala feat. Alguém')).toBe('Som da Sala')
    expect(cleanMeta('Som do Sul ft. Alguém')).toBe('Som do Sul')
    expect(cleanMeta('  Coração   Aberto  ')).toBe('Coracao Aberto')
  })
})

describe('parseLrc', () => {
  it('parses centiseconds, milliseconds, multi-timestamp lines, and skips metadata tags', () => {
    const sample = [
      '[ar:Banda Fictícia]',
      '[ti:Canção de Teste]',
      '[al:Disco Inventado]',
      '[00:05.50]Primeira linha inventada',
      '[00:12.00][00:40.250]Refrão repetido de teste',
      '[00:20.125]Segunda estrofe sintética',
      '[00:25.00]   ',
    ].join('\n')

    expect(parseLrc(sample)).toEqual([
      { time: 5.5, text: 'Primeira linha inventada' },
      { time: 12, text: 'Refrão repetido de teste' },
      { time: 20.125, text: 'Segunda estrofe sintética' },
      { time: 40.25, text: 'Refrão repetido de teste' },
    ])
  })
})

describe('activeLineIndex', () => {
  const lines: LyricLine[] = [
    { time: 8, text: 'Linha um' },
    { time: 16, text: 'Linha dois' },
    { time: 24, text: 'Linha três' },
    { time: 60, text: 'Linha final' },
  ]

  it('returns -1 before the first line and tracks exact boundaries', () => {
    expect(activeLineIndex([], 10)).toBe(-1)
    expect(activeLineIndex(lines, 0)).toBe(-1)
    expect(activeLineIndex(lines, 7.99)).toBe(-1)
    expect(activeLineIndex(lines, 8)).toBe(0)
    expect(activeLineIndex(lines, 15.9)).toBe(0)
    expect(activeLineIndex(lines, 16)).toBe(1)
  })

  it('follows file seconds even for sped-up or cut clips', () => {
    // Sped-up playback at 1.25x reaches file time 25s after 20s of wall clock.
    expect(activeLineIndex(lines, 20 * 1.25)).toBe(2)
    // Cut clip starting at 60s in the file immediately highlights the final line.
    expect(activeLineIndex(lines, 60.5)).toBe(3)
  })
})

describe('fetchLyrics', () => {
  const song: LyricsSong = {
    id: 'song-1',
    name: 'Sinal Verde (Remastered 2020)',
    artist: 'Grupo Teste feat. Parceiro',
    seconds: 180,
  }

  it('fetches exact match via /api/get using cleaned metadata', async () => {
    const fetchMock = vi.fn(async (url: string | URL | Request) => {
      expect(String(url)).toBe('https://lrclib.net/api/get?track_name=Sinal+Verde&artist_name=Grupo+Teste&duration=180')
      return jsonResponse({
        syncedLyrics: '[00:04.00]Linha sincronizada um\n[00:09.50]Linha sincronizada dois',
      })
    })

    const result = await fetchLyrics(song, { fetchImpl: fetchMock as typeof fetch })
    expect(result).toEqual({
      status: 'synced',
      lines: [
        { time: 4, text: 'Linha sincronizada um' },
        { time: 9.5, text: 'Linha sincronizada dois' },
      ],
    })
    expect(fetchMock).toHaveBeenCalledTimes(1)
  })

  it('falls back to /api/search on 404 and rejects candidates off by more than 30s', async () => {
    vi.useFakeTimers()
    const fetchMock = vi.fn(async (url: string | URL | Request) => {
      const target = String(url)
      if (target.startsWith('https://lrclib.net/api/get')) {
        return jsonResponse({}, 404)
      }
      return jsonResponse([
        { trackName: 'Sinal Verde', artistName: 'Grupo Teste', duration: 240, syncedLyrics: '[00:01.00]Versão longa demais' },
        { trackName: 'Sinal Verde', artistName: 'Grupo Teste', duration: 140, syncedLyrics: '[00:01.00]Versão curta demais' },
      ])
    })

    const promise = fetchLyrics(song, { fetchImpl: fetchMock as typeof fetch })
    await vi.runAllTimersAsync()
    const result = await promise
    expect(result).toEqual({ status: 'none' })
    expect(fetchMock).toHaveBeenCalledTimes(2)
  })

  it('picks the closest duration match within 30s during search fallback', async () => {
    vi.useFakeTimers()
    const fetchMock = vi.fn(async (url: string | URL | Request) => {
      const target = String(url)
      if (target.startsWith('https://lrclib.net/api/get')) {
        return jsonResponse({}, 404)
      }
      return jsonResponse([
        { trackName: 'Sinal Verde', artistName: 'Grupo Teste', duration: 205, syncedLyrics: '[00:02.00]Mais distante' },
        { trackName: 'Sinal Verde', artistName: 'Grupo Teste', duration: 182, syncedLyrics: '[00:02.00]Duração quase igual' },
      ])
    })

    const promise = fetchLyrics(song, { fetchImpl: fetchMock as typeof fetch })
    await vi.runAllTimersAsync()
    const result = await promise
    expect(result).toEqual({
      status: 'synced',
      lines: [{ time: 2, text: 'Duração quase igual' }],
    })
  })

  it('caches found results for 30 days and none results for 7 days', async () => {
    vi.useFakeTimers()
    vi.setSystemTime(new Date('2026-01-01T00:00:00Z'))

    const foundFetch = vi.fn(async () => jsonResponse({ plainLyrics: 'Verso simples de teste' }))
    const first = await fetchLyrics(song, { fetchImpl: foundFetch as typeof fetch })
    expect(first).toEqual({ status: 'plain', text: 'Verso simples de teste' })
    expect(foundFetch).toHaveBeenCalledTimes(1)

    // 29 days later: still cached.
    vi.advanceTimersByTime(29 * 24 * 60 * 60 * 1000)
    const cached = await fetchLyrics(song, { fetchImpl: foundFetch as typeof fetch })
    expect(cached).toEqual(first)
    expect(foundFetch).toHaveBeenCalledTimes(1)

    // Past 30 days: cache expired, refetches.
    vi.advanceTimersByTime(2 * 24 * 60 * 60 * 1000)
    resetLyricsRateLimitForTests()
    await fetchLyrics(song, { fetchImpl: foundFetch as typeof fetch })
    expect(foundFetch).toHaveBeenCalledTimes(2)

    // Now test 7-day cache for `none`.
    const missingSong: LyricsSong = { id: 'song-2', name: 'Faixa Sem Letra', seconds: 120 }
    const noneFetch = vi.fn(async () => jsonResponse([]))
    resetLyricsRateLimitForTests()
    expect(await fetchLyrics(missingSong, { fetchImpl: noneFetch as typeof fetch })).toEqual({ status: 'none' })
    expect(noneFetch).toHaveBeenCalledTimes(1)

    // 6 days later: still cached.
    vi.advanceTimersByTime(6 * 24 * 60 * 60 * 1000)
    expect(await fetchLyrics(missingSong, { fetchImpl: noneFetch as typeof fetch })).toEqual({ status: 'none' })
    expect(noneFetch).toHaveBeenCalledTimes(1)

    // Past 7 days: cache expired, refetches.
    vi.advanceTimersByTime(2 * 24 * 60 * 60 * 1000)
    resetLyricsRateLimitForTests()
    expect(await fetchLyrics(missingSong, { fetchImpl: noneFetch as typeof fetch })).toEqual({ status: 'none' })
    expect(noneFetch).toHaveBeenCalledTimes(2)
  })

  it('never caches network errors', async () => {
    const fetchMock = vi.fn()
      .mockRejectedValueOnce(new TypeError('Failed to fetch'))
      .mockResolvedValueOnce(jsonResponse({ plainLyrics: 'Letra recuperada' }))

    const first = await fetchLyrics(song, { fetchImpl: fetchMock as typeof fetch })
    expect(first).toEqual({ status: 'error', message: 'Sem conexão com o LRCLIB.' })

    resetLyricsRateLimitForTests()
    const second = await fetchLyrics(song, { fetchImpl: fetchMock as typeof fetch })
    expect(second).toEqual({ status: 'plain', text: 'Letra recuperada' })
    expect(fetchMock).toHaveBeenCalledTimes(2)
  })
})

describe('LyricsPanel', () => {
  function mountPanel(initialProps: { song?: LyricsSong, fileTime?: number, onClose?: () => void }) {
    vi.stubGlobal('IS_REACT_ACT_ENVIRONMENT', true)
    vi.stubGlobal('window', { HTMLIFrameElement: class {} })
    vi.stubGlobal('document', page)
    const root = createRoot(element('DIV') as Element)
    const onClose = initialProps.onClose ?? vi.fn()
    const render = (props: { song?: LyricsSong, fileTime?: number }) => {
      made.length = 0
      act(() => root.render(<LyricsPanel song={props.song} fileTime={props.fileTime} onClose={onClose} />))
    }
    render(initialProps)
    unmount = () => act(() => root.unmount())
    return { render, onClose }
  }

  it('does not fetch until the user opts in via Ativar letras', async () => {
    const fetchMock = vi.fn(async () => jsonResponse({
      syncedLyrics: '[00:05.00]Primeira frase de teste\n[00:10.00]Segunda frase de teste',
    }))
    vi.stubGlobal('fetch', fetchMock)

    const song: LyricsSong = { id: 's1', name: 'Teste Opt-in', artist: 'Artista', seconds: 90 }
    mountPanel({ song, fileTime: 0 })

    expect(isLyricsEnabled()).toBe(false)
    expect(fetchMock).not.toHaveBeenCalled()
    expect(made.some(({ props }) => props.className === 'lyrics-consent')).toBe(true)

    const enableButton = made.find(({ type, props }) => type === 'button' && props.children === 'Ativar letras')
    expect(enableButton).toBeDefined()

    await act(async () => {
      enableButton!.props.onClick()
      await Promise.resolve()
      await Promise.resolve()
    })

    expect(isLyricsEnabled()).toBe(true)
    expect(fetchMock).toHaveBeenCalledTimes(1)
  })

  it('highlights the active synced lyric line as fileTime advances', async () => {
    setLyricsEnabled(true)
    const fetchMock = vi.fn(async () => jsonResponse({
      syncedLyrics: '[00:05.00]Linha inicial\n[00:12.00]Linha do meio\n[00:20.00]Linha final',
    }))
    vi.stubGlobal('fetch', fetchMock)

    const song: LyricsSong = { id: 's2', name: 'Teste Sync', artist: 'Artista', seconds: 100 }
    const { render } = mountPanel({ song, fileTime: 6 })

    await act(async () => {
      await Promise.resolve()
      await Promise.resolve()
    })

    render({ song, fileTime: 6 })
    let items = made.filter(({ type }) => type === 'li')
    expect(items).toHaveLength(3)
    expect(items.map(({ props }) => props.className)).toEqual([
      'lyrics-line active',
      'lyrics-line',
      'lyrics-line',
    ])

    render({ song, fileTime: 15 })
    items = made.filter(({ type }) => type === 'li')
    expect(items.map(({ props }) => props.className)).toEqual([
      'lyrics-line',
      'lyrics-line active',
      'lyrics-line',
    ])
  })
})
