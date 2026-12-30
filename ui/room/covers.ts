// Cover art loader (embedded file art via /cover/<id>, MusicBrainz/Cover Art Archive,
// and Spotify OAuth PKCE fallback) + OKLCH hue extractor for song colors and visualizer bars (#269).
import { isSpotifyConnected, searchSpotifyCover } from './spotify'

export type CoverInfo = {
  /** Image URL to display (either `/cover/<id>` or Cover Art Archive URL). */
  url?: string
  /** One or two dominant OKLCH hues (degrees 0-360), already avoiding green/red status hues. */
  hues: number[]
}

const cacheKey = 'deejai.covers.v1'
const hitTtlMs = 30 * 24 * 60 * 60 * 1000
const missTtlMs = 7 * 24 * 60 * 60 * 1000
const retryCooldownMs = 15 * 1000
const retryWaitsMs = [1500, 2500, 3500, 5000]

type CachedRemote = { url?: string, at: number }
type RemoteResult = { status: 'found', url: string } | { status: 'none' } | { status: 'retry' }

// Avoid green (--success ~170) and red (--danger ~11) by at least ~40 deg, matching songColors.ts.
const arcs: [number, number][] = [[56, 125], [215, 326]]

/** Clamp an arbitrary hue (0-360) into the nearest allowed arc so status green/red are never confused with song colors. */
export function safeHue(hue: number): number {
  const h = ((hue % 360) + 360) % 360
  for (const [from, to] of arcs) if (h >= from && h <= to) return Math.round(h)
  let best = arcs[0][0], bestDist = 360
  for (const edge of arcs.flat()) {
    const d = Math.min(Math.abs(h - edge), 360 - Math.abs(h - edge))
    if (d < bestDist) { bestDist = d; best = edge }
  }
  return best
}

/** Circular distance in degrees between two hues. */
export function hueDistance(a: number, b: number): number {
  const d = Math.abs((((a - b) % 360) + 360) % 360)
  return Math.min(d, 360 - d)
}

/** Convert sRGB (0..255) to OKLCH { l, c, h }. */
export function rgbToOklch(r255: number, g255: number, b255: number): { l: number, c: number, h: number } {
  const lin = (v: number) => {
    const s = v / 255
    return s <= 0.04045 ? s / 12.92 : ((s + 0.055) / 1.055) ** 2.4
  }
  const r = lin(r255), g = lin(g255), b = lin(b255)
  const l = Math.cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b)
  const m = Math.cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b)
  const s = Math.cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b)
  const L = 0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s
  const A = 1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s
  const B = 0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s
  const c = Math.hypot(A, B)
  const h = ((Math.atan2(B, A) * 180) / Math.PI + 360) % 360
  return { l: L, c, h }
}

/**
 * Extracts 0, 1 or 2 dominant safe OKLCH hues from raw RGBA pixel data.
 * Grayscale / very dark / very washed-out covers return [] so the caller falls back to drawn colors.
 */
export function extractHuesFromRgba(data: Uint8ClampedArray): number[] {
  const bins = new Float64Array(36)
  let totalWeight = 0
  for (let i = 0; i + 3 < data.length; i += 4) {
    if (data[i + 3] < 128) continue
    const { l, c, h } = rgbToOklch(data[i], data[i + 1], data[i + 2])
    if (c < 0.045 || l < 0.12 || l > 0.94) continue
    const bin = Math.floor(h / 10) % 36
    const w = c * (1 - Math.abs(l - 0.55))
    bins[bin] += w
    totalWeight += w
  }
  if (totalWeight < 0.5) return []
  const ranked = [...bins].map((w, i) => ({ w, hue: i * 10 + 5 })).sort((a, b) => b.w - a.w)
  const first = safeHue(ranked[0].hue)
  const secondCandidate = ranked.find(item => item.w >= ranked[0].w * 0.35 && hueDistance(safeHue(item.hue), first) >= 45)
  return secondCandidate ? [first, safeHue(secondCandidate.hue)] : [first]
}

function readRemoteCache(): Record<string, CachedRemote> {
  try {
    const raw = localStorage.getItem(cacheKey)
    if (!raw) return {}
    const parsed: unknown = JSON.parse(raw)
    return parsed && typeof parsed === 'object' ? parsed as Record<string, CachedRemote> : {}
  } catch { return {} }
}

function writeRemoteCache(cache: Record<string, CachedRemote>) {
  try { localStorage.setItem(cacheKey, JSON.stringify(cache)) } catch { /* ignore quota */ }
}

/** Cleans a track title or artist for MusicBrainz search while preserving apostrophes (e.g. "Don't"). */
export function cleanCoverQuery(text: string): string {
  return text
    .split(';')[0]
    .replace(/\([^)]*(?:remaster|live|official|lyrics|audio|video|radio edit|single version|album version|edit|version|feat\.?|ft\.?)[^)]*\)/gi, ' ')
    .replace(/\[[^\]]*\]/g, ' ')
    .replace(/\s+-\s+(?:(?:\d{4}\s+)?remaster(?:ed)?|live(?:\s+at\b.*)?|radio edit|single version|album version)\b.*$/i, '')
    .replace(/\b(?:feat\.?|ft\.?|featuring)\s+.*/i, ' ')
    .replace(/[\\"]/g, ' ')
    .replace(/\s+/g, ' ')
    .trim()
}

function escapeLucene(text: string): string {
  return text.replace(/([\\"])/g, '\\$1')
}

let nextRemoteAt = 0
let remoteEnabled = true

export function disableRemoteCoversForTests() {
  remoteEnabled = false
}

export function resetCoversForTests() {
  nextRemoteAt = 0
  remoteEnabled = true
  store.clear()
  inflight.clear()
  retryAfter.clear()
}

async function rateLimitedFetch(url: string, fetchImpl: typeof fetch, init?: RequestInit): Promise<Response> {
  // Reserve the slot before awaiting so parallel ensureCover calls never burst MusicBrainz's 1 req/s limit.
  const now = Date.now()
  const wait = Math.max(0, nextRemoteAt - now)
  nextRemoteAt = Math.max(now, nextRemoteAt) + 1100
  if (wait > 0) await new Promise(r => setTimeout(r, wait))
  return fetchImpl(url, init)
}

type MbRecording = {
  'artist-credit'?: { name?: string }[]
  releases?: {
    id?: string
    status?: string
    'release-group'?: { 'primary-type'?: string, 'secondary-types'?: string[] }
  }[]
}

function rankReleaseIds(recordings: MbRecording[], artist: string): string[] {
  const wantArtist = artist.toLowerCase()
  const scored: { id: string, score: number }[] = []
  const seen = new Set<string>()
  for (const rec of recordings) {
    const recArtist = (rec['artist-credit'] ?? []).map(a => a.name ?? '').join(' ').toLowerCase()
    const artistMatch = wantArtist && recArtist
      ? (recArtist === wantArtist ? 200 : recArtist.includes(wantArtist) || wantArtist.includes(recArtist) ? 120 : 0)
      : 0
    for (const rel of rec.releases ?? []) {
      if (!rel.id || seen.has(rel.id)) continue
      seen.add(rel.id)
      const rg = rel['release-group']
      const primary = rg?.['primary-type'] ?? ''
      const secondary = rg?.['secondary-types'] ?? []
      let score = artistMatch
      if (rel.status === 'Official') score += 50
      if (primary === 'Album' || primary === 'Single') score += 40
      else if (primary === 'EP') score += 20
      if (secondary.length === 0) score += 60
      else if (secondary.some(t => /compilation|dj-mix|live|remix/i.test(t))) score -= 40
      scored.push({ id: rel.id, score })
    }
  }
  scored.sort((a, b) => b.score - a.score)
  return scored.slice(0, 6).map(item => item.id)
}

export async function fetchCoverArtArchive(
  name: string,
  artist?: string,
  options?: { fetchImpl?: typeof fetch, retryWaits?: number[] },
): Promise<RemoteResult> {
  const title = cleanCoverQuery(name)
  if (!title) return { status: 'none' }
  const art = artist ? cleanCoverQuery(artist) : ''
  const key = `${title.toLowerCase()}|${art.toLowerCase()}`
  const cache = readRemoteCache()
  const hit = cache[key]
  if (hit) {
    const ttl = hit.url ? hitTtlMs : missTtlMs
    if (Date.now() - hit.at < ttl) return hit.url ? { status: 'found', url: hit.url } : { status: 'none' }
  }
  const fetchImpl = options?.fetchImpl ?? globalThis.fetch
  const waits = options?.retryWaits ?? retryWaitsMs
  const q = art ? `recording:"${escapeLucene(title)}" AND artist:"${escapeLucene(art)}"` : `recording:"${escapeLucene(title)}"`
  const mbUrl = `https://musicbrainz.org/ws/2/recording/?query=${encodeURIComponent(q)}&fmt=json&limit=25`

  let res: Response | undefined
  for (let attempt = 0; attempt <= waits.length; attempt++) {
    try {
      res = await rateLimitedFetch(mbUrl, fetchImpl, { headers: { Accept: 'application/json' } })
    } catch {
      if (attempt < waits.length) {
        await new Promise(r => setTimeout(r, waits[attempt]))
        continue
      }
      return { status: 'retry' }
    }
    if (res.status === 429 || res.status === 502 || res.status === 503 || res.status === 504) {
      if (attempt < waits.length) {
        await new Promise(r => setTimeout(r, waits[attempt]))
        continue
      }
      return { status: 'retry' }
    }
    break
  }
  if (!res || !res.ok) return { status: 'retry' }

  let recordings: MbRecording[] = []
  try {
    const json = await res.json() as { recordings?: MbRecording[] }
    recordings = json.recordings ?? []
  } catch {
    return { status: 'retry' }
  }

  const releaseIds = rankReleaseIds(recordings, art)
  let sawTransientError = false
  for (const releaseId of releaseIds) {
    const caaUrl = `https://coverartarchive.org/release/${encodeURIComponent(releaseId)}/front-250`
    try {
      const check = await fetchImpl(caaUrl, { method: 'HEAD' })
      if (check.ok) {
        // Store the stable coverartarchive.org URL, never an ephemeral archive.org storage node.
        cache[key] = { url: caaUrl, at: Date.now() }
        writeRemoteCache(cache)
        return { status: 'found', url: caaUrl }
      }
      if (check.status >= 500 || check.status === 429) sawTransientError = true
    } catch {
      sawTransientError = true
    }
  }
  if (sawTransientError) return { status: 'retry' }
  cache[key] = { at: Date.now() }
  writeRemoteCache(cache)
  return { status: 'none' }
}

function loadImageHues(url: string): Promise<number[]> {
  return new Promise(resolve => {
    if (typeof Image === 'undefined' || typeof document === 'undefined') return resolve([])
    const img = new Image()
    img.crossOrigin = 'anonymous'
    img.onload = () => {
      try {
        const size = 24
        const canvas = document.createElement('canvas')
        canvas.width = size
        canvas.height = size
        const ctx = canvas.getContext('2d', { willReadFrequently: true })
        if (!ctx) return resolve([])
        ctx.drawImage(img, 0, 0, size, size)
        const pixels = ctx.getImageData(0, 0, size, size).data
        resolve(extractHuesFromRgba(pixels))
      } catch {
        resolve([])
      }
    }
    img.onerror = () => resolve([])
    img.src = url
  })
}

const store = new Map<string, CoverInfo>()
const inflight = new Set<string>()
const retryAfter = new Map<string, number>()
const listeners = new Set<() => void>()
let version = 0

function emit() {
  ++version
  for (const fn of listeners) fn()
}

export function subscribeCovers(fn: () => void) {
  listeners.add(fn)
  return () => { listeners.delete(fn) }
}

export function coverSnapshot() { return version }

export function getCover(songId: string): CoverInfo | undefined {
  return store.get(songId)
}

/** Clears cached cover misses (e.g. right after connecting Spotify) so visible songs retry immediately. */
export function clearCoverMisses() {
  for (const [id, info] of store) if (!info.url) store.delete(id)
  retryAfter.clear()
  try {
    const cache = readRemoteCache()
    for (const key of Object.keys(cache)) if (!cache[key]?.url) delete cache[key]
    writeRemoteCache(cache)
  } catch { /* ignore */ }
  emit()
}

/** Lazily loads embedded cover (`/cover/<id>`), MusicBrainz/Cover Art Archive, or Spotify fallback and extracts OKLCH hues. */
export function ensureCover(song: { id: string, name: string, artist?: string }) {
  if (store.has(song.id) || inflight.has(song.id)) return
  const cooldown = retryAfter.get(song.id)
  if (cooldown && Date.now() < cooldown) return
  if (typeof fetch === 'undefined' || typeof window === 'undefined') return
  if (!window.location?.origin || window.location.origin === 'null') return
  inflight.add(song.id)
  void (async () => {
    try {
      const localUrl = `/cover/${encodeURIComponent(song.id)}`
      let url: string | undefined
      try {
        const res = await fetch(localUrl)
        if (res.ok && res.headers.get('content-type')?.startsWith('image/')) url = localUrl
      } catch { /* no embedded cover or offline */ }
      if (!url && remoteEnabled) {
        const spotifyReady = isSpotifyConnected()
        // When Spotify fallback is connected, don't wait 12s on MusicBrainz 503 retries before falling back.
        const remote = await fetchCoverArtArchive(
          song.name,
          song.artist,
          spotifyReady ? { retryWaits: [1000] } : undefined,
        )
        if (remote.status === 'found') {
          url = remote.url
        } else if (spotifyReady) {
          const title = cleanCoverQuery(song.name)
          const artist = song.artist ? cleanCoverQuery(song.artist) : undefined
          if (title) url = await searchSpotifyCover(title, artist)
        } else if (remote.status === 'retry') {
          // Temporary failure: do not lock out the song for the session; retry after a short cooldown.
          retryAfter.set(song.id, Date.now() + retryCooldownMs)
          return
        }
      }
      const hues = url ? await loadImageHues(url) : []
      retryAfter.delete(song.id)
      store.set(song.id, { url, hues })
      emit()
    } finally {
      inflight.delete(song.id)
    }
  })()
}
