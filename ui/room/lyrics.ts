// Synced and plain lyrics lookup via LRCLIB, with local caching and opt-in privacy gate.

export type LyricLine = { time: number, text: string }

export type LyricsResult =
  | { status: 'synced', lines: LyricLine[] }
  | { status: 'plain', text: string }
  | { status: 'none' }
  | { status: 'error', message: string }

export type LyricsSong = { id: string, name: string, artist?: string, seconds?: number }

type CacheEntry = {
  expiresAt: number
  result: Exclude<LyricsResult, { status: 'error' }>
}

type LrcLibRecord = {
  trackName?: string
  artistName?: string
  duration?: number
  syncedLyrics?: string | null
  plainLyrics?: string | null
  instrumental?: boolean
}

const ENABLED_KEY = 'deejai.lyrics.enabled'
const CACHE_KEY = 'deejai.lyrics.cache.v1'
const FOUND_TTL_MS = 30 * 24 * 60 * 60 * 1000
const NONE_TTL_MS = 7 * 24 * 60 * 60 * 1000
const MAX_DURATION_DIFF_SECONDS = 30
const MIN_REQUEST_INTERVAL_MS = 1000
const MAX_CACHE_ENTRIES = 500
const NETWORK_ERROR_MESSAGE = 'Sem conexão com o LRCLIB.'

let nextRequestAt = 0

function storage(): Storage | undefined {
  try {
    return globalThis.localStorage
  } catch {
    return undefined
  }
}

export function isLyricsEnabled(): boolean {
  try {
    return storage()?.getItem(ENABLED_KEY) === 'true'
  } catch {
    return false
  }
}

export function setLyricsEnabled(on: boolean): void {
  try {
    storage()?.setItem(ENABLED_KEY, on ? 'true' : 'false')
  } catch {
    // Storage may be unavailable or full; ignore so the UI stays responsive.
  }
}

/** Strips common release/video/featuring noise and normalizes accents and whitespace for matching. */
export function cleanMeta(text: string): string {
  return text
    .replace(/[\(\[]\s*(?:remaster(?:ed)?|live|official|lyrics?|audio|feat\.?|ft\.?|featuring)\b[^\)\]]*[\)\]]/gi, ' ')
    .replace(/[\(\[]\s*\d{4}\s+remaster(?:ed)?[^\)\]]*[\)\]]/gi, ' ')
    .replace(/\s+(?:feat\.?|ft\.?|featuring)\b.*$/i, '')
    .normalize('NFD')
    .replace(/[\u0300-\u036f]/g, '')
    .replace(/\s+/g, ' ')
    .trim()
}

const TIMESTAMP_RE = /\[(\d+):(\d{2})(?:[.:](\d{1,3}))?\]/g

/** Parses LRC synced lyrics into time-sorted lines, expanding multi-timestamp lines and skipping metadata tags. */
export function parseLrc(lrc: string): LyricLine[] {
  const lines: LyricLine[] = []
  for (const rawLine of lrc.split(/\r?\n/)) {
    const times: number[] = []
    TIMESTAMP_RE.lastIndex = 0
    let match: RegExpExecArray | null
    while ((match = TIMESTAMP_RE.exec(rawLine)) !== null) {
      const minutes = Number(match[1])
      const seconds = Number(match[2])
      const fraction = match[3] ? Number(`0.${match[3]}`) : 0
      times.push(minutes * 60 + seconds + fraction)
    }
    if (!times.length) continue
    const text = rawLine.replace(TIMESTAMP_RE, '').trim()
    if (!text) continue
    for (const time of times) {
      lines.push({ time, text })
    }
  }
  lines.sort((a, b) => a.time - b.time)
  return lines
}

/** Returns the index of the last lyric line at or before `fileSeconds`, or -1 before the first line. */
export function activeLineIndex(lines: LyricLine[], fileSeconds: number): number {
  if (!lines.length || !Number.isFinite(fileSeconds)) return -1
  let low = 0
  let high = lines.length - 1
  let found = -1
  while (low <= high) {
    const mid = (low + high) >> 1
    if (lines[mid].time <= fileSeconds) {
      found = mid
      low = mid + 1
    } else {
      high = mid - 1
    }
  }
  return found
}

function cacheKey(title: string, artist: string, seconds?: number): string {
  const dur = seconds != null && Number.isFinite(seconds) && seconds > 0 ? String(Math.round(seconds)) : ''
  return `${title.toLowerCase()}|${artist.toLowerCase()}|${dur}`
}

function readCache(): Record<string, CacheEntry> {
  try {
    const raw = storage()?.getItem(CACHE_KEY)
    if (!raw) return {}
    const parsed = JSON.parse(raw)
    return parsed && typeof parsed === 'object' ? parsed : {}
  } catch {
    return {}
  }
}

function writeCache(cache: Record<string, CacheEntry>, now: number): void {
  try {
    const entries = Object.entries(cache).filter(([, entry]) => entry && entry.expiresAt > now)
    if (entries.length > MAX_CACHE_ENTRIES) {
      entries.sort((a, b) => b[1].expiresAt - a[1].expiresAt)
      entries.length = MAX_CACHE_ENTRIES
    }
    storage()?.setItem(CACHE_KEY, JSON.stringify(Object.fromEntries(entries)))
  } catch {
    // Ignore quota or storage errors.
  }
}

function getCached(key: string, now: number): Exclude<LyricsResult, { status: 'error' }> | undefined {
  const cache = readCache()
  const entry = cache[key]
  if (!entry) return undefined
  if (entry.expiresAt <= now) {
    delete cache[key]
    writeCache(cache, now)
    return undefined
  }
  return entry.result
}

function setCached(key: string, result: Exclude<LyricsResult, { status: 'error' }>, now: number): void {
  const cache = readCache()
  const ttl = result.status === 'none' ? NONE_TTL_MS : FOUND_TTL_MS
  cache[key] = { expiresAt: now + ttl, result }
  writeCache(cache, now)
}

function wait(ms: number, signal?: AbortSignal): Promise<void> {
  if (ms <= 0) return Promise.resolve()
  if (signal?.aborted) return Promise.reject(new DOMException('Aborted', 'AbortError'))
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => {
      signal?.removeEventListener('abort', onAbort)
      resolve()
    }, ms)
    function onAbort() {
      clearTimeout(timer)
      reject(new DOMException('Aborted', 'AbortError'))
    }
    signal?.addEventListener('abort', onAbort, { once: true })
  })
}

function retryAfterMs(response: Response): number {
  const header = response.headers?.get?.('Retry-After')
  if (!header) return MIN_REQUEST_INTERVAL_MS
  const seconds = Number(header)
  if (Number.isFinite(seconds) && seconds >= 0) return seconds * 1000
  const dateMs = Date.parse(header)
  if (Number.isFinite(dateMs)) return Math.max(0, dateMs - Date.now())
  return MIN_REQUEST_INTERVAL_MS
}

async function rateLimitedFetch(
  url: string,
  fetchImpl: typeof fetch,
  signal?: AbortSignal,
): Promise<Response> {
  const now = Date.now()
  const delay = Math.max(0, nextRequestAt - now)
  nextRequestAt = Math.max(now, nextRequestAt) + MIN_REQUEST_INTERVAL_MS
  await wait(delay, signal)

  const response = await fetchImpl(url, { signal })
  if (response.status === 429) {
    const retryDelay = retryAfterMs(response)
    nextRequestAt = Date.now() + retryDelay + MIN_REQUEST_INTERVAL_MS
    await wait(retryDelay, signal)
    return fetchImpl(url, { signal })
  }
  return response
}

function recordToResult(record: LrcLibRecord): Exclude<LyricsResult, { status: 'error' }> {
  if (record.syncedLyrics) {
    const lines = parseLrc(record.syncedLyrics)
    if (lines.length) return { status: 'synced', lines }
  }
  const plain = record.plainLyrics?.trim()
  if (plain) return { status: 'plain', text: plain }
  return { status: 'none' }
}

function pickBestCandidate(
  records: LrcLibRecord[],
  title: string,
  artist: string,
  seconds?: number,
): LrcLibRecord | undefined {
  const hasDuration = seconds != null && Number.isFinite(seconds) && seconds > 0
  const wantTitle = title.toLowerCase()
  const wantArtist = artist.toLowerCase()

  let best: LrcLibRecord | undefined
  let bestScore = -Infinity

  for (const record of records) {
    const hasLyrics = Boolean(record.syncedLyrics?.trim() || record.plainLyrics?.trim())
    if (!hasLyrics) continue

    let durationDiff = 0
    if (hasDuration) {
      if (typeof record.duration !== 'number' || !Number.isFinite(record.duration)) continue
      durationDiff = Math.abs(record.duration - seconds)
      if (durationDiff > MAX_DURATION_DIFF_SECONDS) continue
    }

    const candTitle = record.trackName ? cleanMeta(record.trackName).toLowerCase() : ''
    const candArtist = record.artistName ? cleanMeta(record.artistName).toLowerCase() : ''
    const titleBonus = candTitle === wantTitle ? 4 : candTitle.includes(wantTitle) ? 2 : 0
    const artistBonus = wantArtist && candArtist ? (candArtist === wantArtist ? 3 : candArtist.includes(wantArtist) ? 1.5 : 0) : 0
    const syncedBonus = record.syncedLyrics?.trim() ? 5 : 0

    // Duration is the strongest signal; each second closer outweighs minor metadata differences.
    const score = syncedBonus + titleBonus + artistBonus - durationDiff * 2
    if (score > bestScore) {
      bestScore = score
      best = record
    }
  }
  return best
}

function isAbortError(error: unknown, signal?: AbortSignal): boolean {
  return Boolean(signal?.aborted) || (error instanceof Error && error.name === 'AbortError')
}

export function resetLyricsRateLimitForTests(): void {
  nextRequestAt = 0
}

export async function fetchLyrics(
  song: LyricsSong,
  options?: { signal?: AbortSignal, fetchImpl?: typeof fetch },
): Promise<LyricsResult> {
  const title = cleanMeta(song.name)
  const artist = song.artist ? cleanMeta(song.artist) : ''
  if (!title) return { status: 'none' }

  const key = cacheKey(title, artist, song.seconds)
  const now = Date.now()
  const cached = getCached(key, now)
  if (cached) return cached

  const fetchImpl = options?.fetchImpl ?? globalThis.fetch
  const signal = options?.signal

  try {
    if (artist) {
      const params = new URLSearchParams({ track_name: title, artist_name: artist })
      if (song.seconds != null && Number.isFinite(song.seconds) && song.seconds > 0) {
        params.set('duration', String(Math.round(song.seconds)))
      }
      const getRes = await rateLimitedFetch(`https://lrclib.net/api/get?${params.toString()}`, fetchImpl, signal)
      if (getRes.ok) {
        const record = (await getRes.json()) as LrcLibRecord
        const result = recordToResult(record)
        setCached(key, result, Date.now())
        return result
      }
      if (getRes.status !== 404) {
        return { status: 'error', message: NETWORK_ERROR_MESSAGE }
      }
    }

    const query = artist ? `${title} ${artist}` : title
    const searchUrl = `https://lrclib.net/api/search?q=${encodeURIComponent(query)}`
    const searchRes = await rateLimitedFetch(searchUrl, fetchImpl, signal)
    if (!searchRes.ok) {
      return { status: 'error', message: NETWORK_ERROR_MESSAGE }
    }

    const records = (await searchRes.json()) as LrcLibRecord[]
    const best = Array.isArray(records) ? pickBestCandidate(records, title, artist, song.seconds) : undefined
    const result: Exclude<LyricsResult, { status: 'error' }> = best ? recordToResult(best) : { status: 'none' }
    setCached(key, result, Date.now())
    return result
  } catch (error) {
    if (isAbortError(error, signal)) throw error
    return { status: 'error', message: NETWORK_ERROR_MESSAGE }
  }
}
