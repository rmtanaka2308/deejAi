import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import {
  cleanSongQuery,
  describeVibe,
  disableSongInfoNetworkForTests,
  escapeLucene,
  fetchSongInfo,
  NO_GENRES_MESSAGE,
  resetSongInfoForTests,
  SONG_INFO_ERROR_MESSAGE,
  translateGenre,
} from './songInfo'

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

beforeEach(() => {
  vi.stubGlobal('localStorage', makeStorage())
  resetSongInfoForTests()
})

afterEach(() => {
  vi.useRealTimers()
  vi.unstubAllGlobals()
})

describe('cleanSongQuery and escapeLucene', () => {
  it('cleans remaster, live, video, featuring, extensions and keeps apostrophes', () => {
    expect(cleanSongQuery("Don't Stop Me Now (Remastered 2011)")).toBe("Don't Stop Me Now")
    expect(cleanSongQuery("Can't Help Falling in Love - 2015 Remaster")).toBe("Can't Help Falling in Love")
    expect(cleanSongQuery('Noite Clara [Official Video]')).toBe('Noite Clara')
    expect(cleanSongQuery('Ritmo Novo feat. Convidado')).toBe('Ritmo Novo')
    expect(cleanSongQuery('Artista A; Artista B')).toBe('Artista A')
    expect(cleanSongQuery('faixa_teste.mp3')).toBe('faixa_teste')
  })

  it('escapes backslashes and quotes for Lucene phrase queries', () => {
    expect(escapeLucene('Say "Hi" \\ Now')).toBe('Say \\"Hi\\" \\\\ Now')
  })
})

describe('translateGenre and describeVibe', () => {
  it('translates common genres to pt-BR and preserves unknown tags', () => {
    expect(translateGenre('electronic')).toBe('Eletrônica')
    expect(translateGenre('hip hop')).toBe('Hip hop')
    expect(translateGenre('bossa nova')).toBe('Bossa nova')
    expect(translateGenre('classical')).toBe('Música clássica')
    expect(translateGenre('shoegaze')).toBe('Shoegaze')
    expect(translateGenre('MPB')).toBe('MPB')
  })

  it('derives vibe from genres/tags and optional BPM tempo buckets without inventing when empty', () => {
    expect(describeVibe([], [], 128)).toBe(NO_GENRES_MESSAGE)
    expect(describeVibe([], [])).toBe(NO_GENRES_MESSAGE)

    const calm = describeVibe(['Bossa nova'], [], 78)
    expect(calm).toContain('Estimativa')
    expect(calm).toContain('mais calma')
    expect(calm).toContain('78 BPM')

    const moderate = describeVibe(['Pop'], [], 108)
    expect(moderate).toContain('moderada')
    expect(moderate).toContain('108 BPM')

    const upbeat = describeVibe(['House', 'Eletrônica'], [], 128)
    expect(upbeat).toContain('mais agitada')
    expect(upbeat).toContain('dançante')

    const noBpm = describeVibe(['Jazz'], ['chill'])
    expect(noBpm).toContain('Estimativa pelas tags')
    expect(noBpm).not.toContain('BPM')
  })
})

describe('fetchSongInfo', () => {
  it('searches with cleaned title and artist, looks up recording genres/tags, and returns structured info', async () => {
    vi.useFakeTimers()
    const calls: string[] = []
    const fakeFetch = vi.fn(async (url: string | URL | Request) => {
      const href = String(url)
      calls.push(href)
      if (href.includes('/ws/2/recording/?query=')) {
        expect(href).toContain('fmt=json')
        expect(href).toContain('limit=5')
        const decoded = decodeURIComponent(href)
        expect(decoded).toContain('recording:"Don\'t Stop"')
        expect(decoded).toContain('AND artist:"Banda Sol"')
        return jsonResponse({
          recordings: [{
            id: 'rec-1',
            title: "Don't Stop",
            score: 100,
            'artist-credit': [{ name: 'Banda Sol' }],
            releases: [{
              id: 'rel-1',
              title: 'Primeiro Álbum',
              status: 'Official',
              date: '2021-05-10',
              'release-group': { id: 'rg-1', 'primary-type': 'Album', 'secondary-types': [] },
            }],
          }],
        })
      }
      if (href.includes('/ws/2/recording/rec-1?')) {
        expect(href).toContain('inc=genres+tags+artist-credits+releases+release-groups')
        return jsonResponse({
          id: 'rec-1',
          title: "Don't Stop",
          'first-release-date': '2021-05-10',
          'artist-credit': [{ name: 'Banda Sol' }],
          genres: [{ name: 'electronic', count: 5 }, { name: 'pop', count: 3 }],
          tags: [{ name: 'electronic', count: 5 }, { name: 'synthwave', count: 2 }, { name: 'seen live', count: 10 }],
          releases: [{
            id: 'rel-1',
            title: 'Primeiro Álbum',
            status: 'Official',
            date: '2021-05-10',
            'release-group': { id: 'rg-1', 'primary-type': 'Album', 'secondary-types': [] },
          }],
        })
      }
      throw new Error('Unexpected URL: ' + href)
    })

    const promise = fetchSongInfo(
      { name: "Don't Stop (Remastered 2024)", artist: 'Banda Sol; Convidado', bpm: 126 },
      { fetchImpl: fakeFetch as typeof fetch, retryWaits: [10] },
    )
    await vi.runAllTimersAsync()
    const result = await promise

    expect(calls).toHaveLength(2)
    expect(result.status).toBe('found')
    if (result.status !== 'found') return
    expect(result.info.title).toBe("Don't Stop")
    expect(result.info.artist).toBe('Banda Sol')
    expect(result.info.genres).toEqual(['Eletrônica', 'Pop'])
    expect(result.info.tags).toEqual(['Synthwave'])
    expect(result.info.releases).toEqual(['Primeiro Álbum'])
    expect(result.info.releaseDate).toBe('2021-05-10')
    expect(result.info.mbid).toBe('rec-1')
    expect(result.info.sourceUrl).toBe('https://musicbrainz.org/recording/rec-1')
    expect(result.info.vibe).toContain('mais agitada')
  })

  it('chooses the matching artist and studio album over wrong artist or compilation/live releases', async () => {
    vi.useFakeTimers()
    const fakeFetch = vi.fn(async (url: string | URL | Request) => {
      const href = String(url)
      if (href.includes('/ws/2/recording/?query=')) {
        return jsonResponse({
          recordings: [
            {
              id: 'wrong-artist',
              title: 'Maré Alta',
              score: 100,
              'artist-credit': [{ name: 'Outro Cantor' }],
              releases: [{ status: 'Official', 'release-group': { 'primary-type': 'Album', 'secondary-types': [] } }],
            },
            {
              id: 'live-comp',
              title: 'Maré Alta (Live)',
              score: 98,
              'artist-credit': [{ name: 'Nina Sul' }],
              releases: [{ status: 'Official', 'release-group': { 'primary-type': 'Album', 'secondary-types': ['Compilation', 'Live'] } }],
            },
            {
              id: 'studio-right',
              title: 'Maré Alta',
              score: 90,
              'artist-credit': [{ name: 'Nina Sul' }],
              releases: [{ id: 'r1', title: 'Costa Clara', status: 'Official', 'release-group': { id: 'rg-studio', 'primary-type': 'Album', 'secondary-types': [] } }],
            },
          ],
        })
      }
      expect(href).toContain('/ws/2/recording/studio-right?')
      return jsonResponse({
        id: 'studio-right',
        title: 'Maré Alta',
        'artist-credit': [{ name: 'Nina Sul' }],
        genres: [{ name: 'mpb', count: 4 }],
        tags: [],
        releases: [{ id: 'r1', title: 'Costa Clara', status: 'Official', date: '2020' }],
      })
    })

    const promise = fetchSongInfo(
      { name: 'Maré Alta', artist: 'Nina Sul' },
      { fetchImpl: fakeFetch as typeof fetch, retryWaits: [10] },
    )
    await vi.runAllTimersAsync()
    const result = await promise

    expect(result.status).toBe('found')
    if (result.status === 'found') {
      expect(result.info.mbid).toBe('studio-right')
      expect(result.info.genres).toEqual(['MPB'])
    }

    // Wrong artist alone must never win when an artist was specified.
    const wrongOnlyFetch = vi.fn(async () => jsonResponse({
      recordings: [{
        id: 'wrong-only',
        title: 'Outra Música',
        score: 100,
        'artist-credit': [{ name: 'Artista Totalmente Diferente' }],
      }],
    }))
    resetSongInfoForTests()
    const wrongPromise = fetchSongInfo(
      { name: 'Outra Música', artist: 'Artista Esperado' },
      { fetchImpl: wrongOnlyFetch as typeof fetch, retryWaits: [10] },
    )
    await vi.runAllTimersAsync()
    expect(await wrongPromise).toEqual({ status: 'none' })
  })

  it('falls back to release-group lookup when recording has no genres/tags and stays within 3 requests', async () => {
    vi.useFakeTimers()
    const calls: string[] = []
    const fakeFetch = vi.fn(async (url: string | URL | Request) => {
      const href = String(url)
      calls.push(href)
      if (href.includes('/ws/2/recording/?query=')) {
        return jsonResponse({
          recordings: [{
            id: 'rec-2',
            title: 'Brisa Leve',
            score: 95,
            'artist-credit': [{ name: 'Lia Vale' }],
            releases: [{
              id: 'rel-2',
              title: 'Manhãs',
              status: 'Official',
              date: '2019',
              'release-group': { id: 'rg-2', 'primary-type': 'Album', 'secondary-types': [] },
            }],
          }],
        })
      }
      if (href.includes('/ws/2/recording/rec-2?')) {
        return jsonResponse({
          id: 'rec-2',
          title: 'Brisa Leve',
          'artist-credit': [{ name: 'Lia Vale' }],
          genres: [],
          tags: [],
          releases: [{
            id: 'rel-2',
            title: 'Manhãs',
            status: 'Official',
            date: '2019',
            'release-group': { id: 'rg-2', 'primary-type': 'Album', 'secondary-types': [] },
          }],
        })
      }
      if (href.includes('/ws/2/release-group/rg-2?')) {
        expect(href).toContain('inc=genres+tags')
        return jsonResponse({
          id: 'rg-2',
          genres: [{ name: 'bossa nova', count: 6 }],
          tags: [{ name: 'brazilian', count: 3 }],
        })
      }
      throw new Error('Unexpected URL: ' + href)
    })

    const promise = fetchSongInfo({ name: 'Brisa Leve', artist: 'Lia Vale' }, { fetchImpl: fakeFetch as typeof fetch })
    await vi.runAllTimersAsync()
    const result = await promise

    expect(calls).toHaveLength(3)
    expect(result.status).toBe('found')
    if (result.status === 'found') {
      expect(result.info.genres).toEqual(['Bossa nova'])
      expect(result.info.tags).toEqual(['Música brasileira'])
    }
  })

  it('caches found results (30d) and misses (7d), deduplicates concurrent calls, and honors BPM on cache hits', async () => {
    vi.useFakeTimers()
    vi.setSystemTime(new Date('2026-06-01T00:00:00Z'))

    let searchCount = 0
    const fakeFetch = vi.fn(async (url: string | URL | Request) => {
      const href = String(url)
      if (href.includes('/ws/2/recording/?query=')) {
        searchCount++
        return jsonResponse({
          recordings: [{
            id: 'rec-cache',
            title: 'Pulso',
            score: 100,
            'artist-credit': [{ name: 'Caio Luz' }],
          }],
        })
      }
      return jsonResponse({
        id: 'rec-cache',
        title: 'Pulso',
        'artist-credit': [{ name: 'Caio Luz' }],
        genres: [{ name: 'soul', count: 4 }],
        tags: [],
      })
    })

    // Concurrent duplicate queries share a single MusicBrainz lookup.
    const p1 = fetchSongInfo({ name: 'Pulso', artist: 'Caio Luz', bpm: 80 }, { fetchImpl: fakeFetch as typeof fetch })
    const p2 = fetchSongInfo({ name: '  pulso ', artist: 'CAIO LUZ', bpm: 130 }, { fetchImpl: fakeFetch as typeof fetch })
    await vi.runAllTimersAsync()
    const [r1, r2] = await Promise.all([p1, p2])

    expect(searchCount).toBe(1)
    expect(fakeFetch).toHaveBeenCalledTimes(2)
    expect(r1.status).toBe('found')
    expect(r2.status).toBe('found')
    if (r1.status === 'found' && r2.status === 'found') {
      expect(r1.info.vibe).toContain('mais calma')
      expect(r2.info.vibe).toContain('mais agitada')
    }

    // 29 days later: still cached even with network disabled.
    vi.advanceTimersByTime(29 * 24 * 60 * 60 * 1000)
    disableSongInfoNetworkForTests()
    const cached = await fetchSongInfo({ name: 'Pulso', artist: 'Caio Luz' }, { fetchImpl: fakeFetch as typeof fetch })
    expect(cached.status).toBe('found')
    expect(fakeFetch).toHaveBeenCalledTimes(2)

    // Past 30 days: cache expires and fetches again.
    vi.advanceTimersByTime(2 * 24 * 60 * 60 * 1000)
    resetSongInfoForTests()
    const p3 = fetchSongInfo({ name: 'Pulso', artist: 'Caio Luz' }, { fetchImpl: fakeFetch as typeof fetch })
    await vi.runAllTimersAsync()
    await p3
    expect(searchCount).toBe(2)

    // Misses are cached for 7 days.
    const missFetch = vi.fn(async () => jsonResponse({ recordings: [] }))
    resetSongInfoForTests()
    const m1 = fetchSongInfo({ name: 'Inexistente' }, { fetchImpl: missFetch as typeof fetch })
    await vi.runAllTimersAsync()
    expect(await m1).toEqual({ status: 'none' })
    expect(missFetch).toHaveBeenCalledTimes(1)

    vi.advanceTimersByTime(6 * 24 * 60 * 60 * 1000)
    expect(await fetchSongInfo({ name: 'Inexistente' }, { fetchImpl: missFetch as typeof fetch })).toEqual({ status: 'none' })
    expect(missFetch).toHaveBeenCalledTimes(1)

    vi.advanceTimersByTime(2 * 24 * 60 * 60 * 1000)
    resetSongInfoForTests()
    const m2 = fetchSongInfo({ name: 'Inexistente' }, { fetchImpl: missFetch as typeof fetch })
    await vi.runAllTimersAsync()
    expect(await m2).toEqual({ status: 'none' })
    expect(missFetch).toHaveBeenCalledTimes(2)
  })

  it('retries 429 and 503 responses and returns friendly error without throwing when retries fail', async () => {
    vi.useFakeTimers()
    let attempts = 0
    const recoveringFetch = vi.fn(async (url: string | URL | Request) => {
      const href = String(url)
      if (href.includes('/ws/2/recording/?query=')) {
        attempts++
        if (attempts === 1) return jsonResponse({}, 429, { 'Retry-After': '1' })
        if (attempts === 2) return jsonResponse({}, 503)
        return jsonResponse({
          recordings: [{ id: 'rec-ok', title: 'Lume', score: 100, 'artist-credit': [{ name: 'Trio' }] }],
        })
      }
      return jsonResponse({
        id: 'rec-ok',
        title: 'Lume',
        'artist-credit': [{ name: 'Trio' }],
        genres: [{ name: 'rock', count: 2 }],
        tags: [],
      })
    })

    const okPromise = fetchSongInfo(
      { name: 'Lume', artist: 'Trio' },
      { fetchImpl: recoveringFetch as typeof fetch, retryWaits: [100, 100] },
    )
    await vi.runAllTimersAsync()
    const okResult = await okPromise
    expect(attempts).toBe(3)
    expect(okResult.status).toBe('found')

    // Persistent 503 returns friendly error and is NOT cached.
    localStorage.clear()
    resetSongInfoForTests()
    const failingFetch = vi.fn(async () => jsonResponse({}, 503))
    const errPromise = fetchSongInfo(
      { name: 'Falha Temporária' },
      { fetchImpl: failingFetch as typeof fetch, retryWaits: [50] },
    )
    await vi.runAllTimersAsync()
    expect(await errPromise).toEqual({ status: 'error', message: SONG_INFO_ERROR_MESSAGE })
    expect(failingFetch).toHaveBeenCalledTimes(2)
    expect(localStorage.getItem('deejai.songinfo.cache.v1')).toBeNull()
  })

  it('spaces concurrent distinct searches using the global ~1 req/s queue', async () => {
    vi.useFakeTimers()
    vi.setSystemTime(new Date('2026-06-01T12:00:00Z'))
    const timestamps: number[] = []
    const fakeFetch = vi.fn(async () => {
      timestamps.push(Date.now())
      return jsonResponse({ recordings: [] })
    })

    const p1 = fetchSongInfo({ name: 'Música Um' }, { fetchImpl: fakeFetch as typeof fetch })
    const p2 = fetchSongInfo({ name: 'Música Dois' }, { fetchImpl: fakeFetch as typeof fetch })
    const p3 = fetchSongInfo({ name: 'Música Três' }, { fetchImpl: fakeFetch as typeof fetch })
    await vi.runAllTimersAsync()
    await Promise.all([p1, p2, p3])

    expect(timestamps).toHaveLength(3)
    expect(timestamps[1] - timestamps[0]).toBeGreaterThanOrEqual(1000)
    expect(timestamps[2] - timestamps[1]).toBeGreaterThanOrEqual(1000)
  })

  it('aborts promptly when caller AbortSignal fires', async () => {
    const controller = new AbortController()
    const fakeFetch = vi.fn((_url: string | URL | Request, init?: RequestInit) => new Promise<Response>((_resolve, reject) => {
      init?.signal?.addEventListener('abort', () => reject(new DOMException('Aborted', 'AbortError')), { once: true })
    }))

    const promise = fetchSongInfo(
      { name: 'Cancelada' },
      { fetchImpl: fakeFetch as typeof fetch, signal: controller.signal },
    )
    controller.abort()
    await expect(promise).rejects.toMatchObject({ name: 'AbortError' })
    expect(localStorage.getItem('deejai.songinfo.cache.v1')).toBeNull()
  })
})
