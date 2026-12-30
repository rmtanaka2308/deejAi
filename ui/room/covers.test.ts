import { expect, it } from 'vitest'
import { extractHuesFromRgba, hueDistance, safeHue } from './covers'
import { songColorPairs } from './songColors'

function solid(r: number, g: number, b: number, count = 64) {
  const data = new Uint8ClampedArray(count * 4)
  for (let i = 0; i < count; i++) {
    data[i * 4] = r
    data[i * 4 + 1] = g
    data[i * 4 + 2] = b
    data[i * 4 + 3] = 255
  }
  return data
}

it('extracts one hue from a single-tone cover and avoids status green/red', () => {
  // Pure vivid blue
  const blue = extractHuesFromRgba(solid(30, 80, 230))
  expect(blue).toHaveLength(1)
  expect(blue[0]).toBeGreaterThanOrEqual(215)
  expect(blue[0]).toBeLessThanOrEqual(326)

  // Pure green (~145 deg) and pure red (~29 deg) must be clamped outside forbidden status arcs.
  expect(safeHue(170)).not.toBe(170)
  expect(safeHue(11)).not.toBe(11)
})

it('extracts two distinct hues from a two-tone cover and none from grayscale', () => {
  const left = solid(240, 180, 20, 32) // warm gold (~85 deg)
  const right = solid(50, 100, 240, 32) // blue (~265 deg)
  const both = new Uint8ClampedArray(left.length + right.length)
  both.set(left, 0)
  both.set(right, left.length)
  const hues = extractHuesFromRgba(both)
  expect(hues).toHaveLength(2)
  expect(hueDistance(hues[0], hues[1])).toBeGreaterThanOrEqual(45)

  // Grayscale returns [] so songColors falls back to drawn hues.
  expect(extractHuesFromRgba(solid(120, 120, 120))).toEqual([])
})

it('keeps neighboring songs at least 60 degrees apart even when covers have similar tones', () => {
  const songs = [{ id: 'a' }, { id: 'b' }]
  const pair = songColorPairs(songs, id => id === 'a' ? [90] : [95, 260])
  expect(pair(songs[0]).color).toContain(' 90)')
  // Second song picks its alternate cover hue (260) because 95 is too close to 90.
  expect(pair(songs[1]).color).toContain(' 260)')
})

// @ts-expect-error Vite raw import for CSP verification
import indexHtml from '../index.html?raw'
import { cleanCoverQuery, fetchCoverArtArchive, resetCoversForTests } from './covers'

it('keeps apostrophes in MusicBrainz queries and strips remaster suffixes', () => {
  expect(cleanCoverQuery("Don't Stop The Music - Remastered 2011")).toBe("Don't Stop The Music")
  expect(cleanCoverQuery('Artist A; Artist B')).toBe('Artist A')
})

it('retries MusicBrainz 503 and returns stable coverartarchive.org URL', async () => {
  resetCoversForTests()
  let calls = 0
  const fakeFetch: typeof fetch = (async (url: string | URL | Request, init?: RequestInit) => {
    const href = String(url)
    if (href.includes('musicbrainz.org')) {
      calls++
      if (calls === 1) return new Response('busy', { status: 503 })
      return new Response(JSON.stringify({
        recordings: [{
          'artist-credit': [{ name: 'a-ha' }],
          releases: [{ id: 'rel-1', status: 'Official', 'release-group': { 'primary-type': 'Album', 'secondary-types': [] } }],
        }],
      }), { status: 200, headers: { 'content-type': 'application/json' } })
    }
    expect(init?.method).toBe('HEAD')
    return { ok: true, status: 200, url: 'https://dn123.ca.archive.org/0/items/mbid-rel-1/cover.jpg' } as Response
  }) as typeof fetch

  const result = await fetchCoverArtArchive('Take on Me', 'a-ha', { fetchImpl: fakeFetch, retryWaits: [1, 1] })
  expect(calls).toBe(2)
  expect(result).toEqual({ status: 'found', url: 'https://coverartarchive.org/release/rel-1/front-250' })
})

it('allows LRCLIB, MusicBrainz, Cover Art Archive and archive.org redirects in index.html CSP', () => {
  for (const host of ['https://lrclib.net', 'https://musicbrainz.org', 'https://coverartarchive.org', 'https://archive.org', 'https://*.archive.org']) {
    expect(indexHtml).toContain(host)
  }
  expect(indexHtml).toContain("connect-src 'self'")
  expect(indexHtml).toContain("img-src 'self'")
})
