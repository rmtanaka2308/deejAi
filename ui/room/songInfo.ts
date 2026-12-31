// MusicBrainz public recording lookup for genre, style tags, releases and plain-language vibe estimate.
// No API key or secret token is used; requests respect MusicBrainz's ~1 req/s rate limit and are cached locally.

export type SongInfoQuery = {
  name: string
  artist?: string
  bpm?: number
}

export type SongInfo = {
  title: string
  artist?: string
  genres: string[]
  tags: string[]
  releases: string[]
  releaseDate?: string
  vibe: string
  sourceUrl: string
  mbid?: string
}

export type SongInfoResult =
  | { status: 'found', info: SongInfo }
  | { status: 'none' }
  | { status: 'error', message: string }

export type FetchSongInfoOptions = {
  fetchImpl?: typeof fetch
  signal?: AbortSignal
  retryWaits?: number[]
  timeoutMs?: number
  /** Set to false to disable network access (cache hits are still served). */
  allowNetwork?: boolean
}

type StoredSongInfo = Omit<SongInfo, 'vibe'>

type CacheEntry = {
  at: number
  expiresAt: number
  result: { status: 'found', info: StoredSongInfo } | { status: 'none' }
}

type MbArtistCredit = {
  name?: string
  joinphrase?: string
  artist?: { name?: string }
}

type MbTag = {
  name?: string
  count?: number
}

type MbReleaseGroup = {
  id?: string
  title?: string
  'primary-type'?: string
  'secondary-types'?: string[]
  genres?: MbTag[]
  tags?: MbTag[]
}

type MbRelease = {
  id?: string
  title?: string
  status?: string
  date?: string
  'release-group'?: MbReleaseGroup
}

type MbRecording = {
  id?: string
  title?: string
  score?: number
  disambiguation?: string
  'first-release-date'?: string
  'artist-credit'?: MbArtistCredit[]
  genres?: MbTag[]
  tags?: MbTag[]
  releases?: MbRelease[]
}

type InflightEntry = {
  fetchImpl: typeof fetch
  controller: AbortController
  waiters: number
  promise: Promise<{ status: 'found', info: StoredSongInfo } | { status: 'none' } | { status: 'error', message: string }>
}

const CACHE_KEY = 'deejai.songinfo.cache.v1'
const FOUND_TTL_MS = 30 * 24 * 60 * 60 * 1000
const NONE_TTL_MS = 7 * 24 * 60 * 60 * 1000
const MAX_CACHE_ENTRIES = 300
const MIN_REQUEST_INTERVAL_MS = 1100
const DEFAULT_TIMEOUT_MS = 10_000
const DEFAULT_RETRY_WAITS_MS = [1200, 2400]
const MAX_RETRY_AFTER_MS = 5000
const MAX_REQUESTS_PER_SEARCH = 3
const MAX_GENRES = 8
const MAX_TAGS = 12
const MAX_RELEASES = 4

export const SONG_INFO_ERROR_MESSAGE = 'Não foi possível consultar o MusicBrainz agora. Tente de novo.'
export const NO_GENRES_MESSAGE = 'O MusicBrainz não tem estilo cadastrado para esta música.'

let nextRequestAt = 0
let networkEnabled = true
const inflight = new Map<string, InflightEntry>()

/** Disables real network calls in tests (cached entries still resolve). */
export function disableSongInfoNetworkForTests(): void {
  networkEnabled = false
}

/** Resets rate limiter, in-flight map and network toggle between tests. */
export function resetSongInfoForTests(): void {
  nextRequestAt = 0
  networkEnabled = true
  inflight.clear()
}

function storage(): Storage | undefined {
  try {
    return globalThis.localStorage
  } catch {
    return undefined
  }
}

/** Cleans a track title or artist for MusicBrainz search while preserving apostrophes (e.g. "Don't"). */
export function cleanSongQuery(text: string): string {
  return text
    .split(';')[0]
    .replace(/\.(?:mp3|wav|flac|m4a|ogg|aac|aiff?|wma|opus)$/i, '')
    .replace(/\([^)]*(?:remaster(?:ed)?|live|official|lyrics?|audio|video|radio edit|single version|album version|deluxe|bonus track|edit|version|feat\.?|ft\.?|featuring)[^)]*\)/gi, ' ')
    .replace(/\[[^\]]*\]/g, ' ')
    .replace(/\s+-\s+(?:(?:\d{4}\s+)?remaster(?:ed)?|live(?:\s+at\b.*)?|radio edit|single version|album version)\b.*$/i, '')
    .replace(/\b(?:feat\.?|ft\.?|featuring)\s+.*/i, ' ')
    .replace(/[\\"]/g, ' ')
    .replace(/\s+/g, ' ')
    .trim()
}

/** Escapes characters that have special meaning inside a Lucene double-quoted phrase. */
export function escapeLucene(text: string): string {
  return text.replace(/([\\"])/g, '\\$1')
}

function normalizeForMatch(text: string): string {
  return cleanSongQuery(text)
    .normalize('NFD')
    .replace(/[\u0300-\u036f]/g, '')
    .normalize('NFC')
    .toLowerCase()
    .replace(/[^\p{L}\p{N}]+/gu, ' ')
    .replace(/\s+/g, ' ')
    .trim()
}

function compactText(text: string): string {
  return normalizeForMatch(text).replace(/\s+/g, '')
}

function normalizeCacheKey(title: string, artist: string): string {
  return `${title.toLowerCase().replace(/\s+/g, ' ').trim()}|${artist.toLowerCase().replace(/\s+/g, ' ').trim()}`
}

function readCache(): Record<string, CacheEntry> {
  try {
    const raw = storage()?.getItem(CACHE_KEY)
    if (!raw) return {}
    const parsed: unknown = JSON.parse(raw)
    return parsed && typeof parsed === 'object' ? parsed as Record<string, CacheEntry> : {}
  } catch {
    return {}
  }
}

function writeCache(cache: Record<string, CacheEntry>, now: number): void {
  try {
    const valid = Object.entries(cache).filter(([, entry]) => entry && entry.expiresAt > now)
    if (valid.length > MAX_CACHE_ENTRIES) {
      valid.sort((a, b) => b[1].at - a[1].at)
      valid.length = MAX_CACHE_ENTRIES
    }
    storage()?.setItem(CACHE_KEY, JSON.stringify(Object.fromEntries(valid)))
  } catch {
    // Ignore storage quota or privacy-mode errors so search stays usable.
  }
}

function getCached(key: string, now: number): CacheEntry['result'] | undefined {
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

function setCached(key: string, result: CacheEntry['result'], now: number): void {
  const cache = readCache()
  const ttl = result.status === 'none' ? NONE_TTL_MS : FOUND_TTL_MS
  cache[key] = { at: now, expiresAt: now + ttl, result }
  writeCache(cache, now)
}

function abortError(): DOMException {
  return new DOMException('Aborted', 'AbortError')
}

function wait(ms: number, signal?: AbortSignal): Promise<void> {
  if (signal?.aborted) return Promise.reject(abortError())
  if (ms <= 0) return Promise.resolve()
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => {
      signal?.removeEventListener('abort', onAbort)
      resolve()
    }, ms)
    function onAbort() {
      clearTimeout(timer)
      reject(abortError())
    }
    signal?.addEventListener('abort', onAbort, { once: true })
  })
}

function retryAfterMs(response: Response): number | undefined {
  const header = response.headers?.get?.('Retry-After')
  if (!header) return undefined
  const seconds = Number(header)
  if (Number.isFinite(seconds) && seconds >= 0) return Math.min(seconds * 1000, MAX_RETRY_AFTER_MS)
  const dateMs = Date.parse(header)
  if (Number.isFinite(dateMs)) return Math.min(Math.max(0, dateMs - Date.now()), MAX_RETRY_AFTER_MS)
  return undefined
}

async function fetchWithTimeout(
  url: string,
  fetchImpl: typeof fetch,
  timeoutMs: number,
  signal?: AbortSignal,
): Promise<Response> {
  if (signal?.aborted) throw abortError()
  const controller = new AbortController()
  const timer = setTimeout(() => controller.abort(), timeoutMs)
  const onAbort = () => controller.abort()
  signal?.addEventListener('abort', onAbort, { once: true })
  try {
    return await fetchImpl(url, {
      headers: { Accept: 'application/json' },
      signal: controller.signal,
    })
  } finally {
    clearTimeout(timer)
    signal?.removeEventListener('abort', onAbort)
  }
}

async function rateLimitedFetch(
  url: string,
  fetchImpl: typeof fetch,
  waits: number[],
  timeoutMs: number,
  signal?: AbortSignal,
): Promise<Response | undefined> {
  for (let attempt = 0; attempt <= waits.length; attempt++) {
    if (signal?.aborted) throw abortError()
    // Reserve the next global slot synchronously before awaiting so concurrent searches never burst MusicBrainz.
    const now = Date.now()
    const scheduled = Math.max(now, nextRequestAt)
    nextRequestAt = scheduled + MIN_REQUEST_INTERVAL_MS
    await wait(scheduled - now, signal)

    let response: Response | undefined
    try {
      response = await fetchWithTimeout(url, fetchImpl, timeoutMs, signal)
    } catch (error) {
      if (signal?.aborted) throw abortError()
      if (attempt < waits.length) {
        await wait(waits[attempt], signal)
        continue
      }
      return undefined
    }

    if (response.status === 429 || response.status === 502 || response.status === 503 || response.status === 504) {
      if (attempt < waits.length) {
        const headerDelay = response.status === 429 ? retryAfterMs(response) : undefined
        const backoff = headerDelay ?? waits[attempt]
        nextRequestAt = Math.max(nextRequestAt, Date.now() + backoff)
        await wait(backoff, signal)
        continue
      }
      return response
    }
    return response
  }
  return undefined
}

function formatArtistCredit(credits?: MbArtistCredit[]): string | undefined {
  if (!credits?.length) return undefined
  const joined = credits
    .map(c => `${c.name ?? c.artist?.name ?? ''}${c.joinphrase ?? ''}`)
    .join('')
    .replace(/\s+/g, ' ')
    .trim()
  return joined || undefined
}

function artistMatchScore(credits: MbArtistCredit[] | undefined, wantArtist: string): number {
  const want = normalizeForMatch(wantArtist)
  if (!want) return 0
  const wantCompact = compactText(wantArtist)
  const names: string[] = []
  const full = formatArtistCredit(credits)
  if (full) names.push(full)
  for (const credit of credits ?? []) {
    if (credit.name) names.push(credit.name)
    if (credit.artist?.name) names.push(credit.artist.name)
  }
  if (!names.length) return -1

  let best = -1
  for (const raw of names) {
    const norm = normalizeForMatch(raw)
    const comp = compactText(raw)
    if (!norm) continue
    if (norm === want || (wantCompact && comp === wantCompact)) {
      return 400
    }
    if (norm.includes(want) || want.includes(norm) || (wantCompact.length >= 3 && (comp.includes(wantCompact) || wantCompact.includes(comp)))) {
      best = Math.max(best, 220)
      continue
    }
    const wantTokens = want.split(' ').filter(t => t.length >= 2)
    const candTokens = new Set(norm.split(' ').filter(t => t.length >= 2))
    const overlap = wantTokens.filter(t => candTokens.has(t)).length
    const needed = wantTokens.length <= 2 ? wantTokens.length : Math.ceil(wantTokens.length * 0.75)
    if (wantTokens.length > 0 && overlap >= needed) {
      best = Math.max(best, 100)
    }
  }
  return best
}

function scoreRelease(release: MbRelease): number {
  const rg = release['release-group']
  const primary = rg?.['primary-type'] ?? ''
  const secondary = rg?.['secondary-types'] ?? []
  let score = 0
  if (release.status === 'Official') score += 50
  if (primary === 'Album' || primary === 'Single') score += 40
  else if (primary === 'EP') score += 20
  if (secondary.length === 0) score += 60
  else if (secondary.some(type => /compilation|dj-mix|live|remix|karaoke|demo/i.test(type))) score -= 55
  return score
}

function pickPrimaryReleaseGroupId(releases?: MbRelease[]): string | undefined {
  if (!releases?.length) return undefined
  let bestId: string | undefined
  let bestScore = -Infinity
  for (const release of releases) {
    const rgId = release['release-group']?.id
    if (!rgId) continue
    const score = scoreRelease(release)
    if (score > bestScore) {
      bestScore = score
      bestId = rgId
    }
  }
  return bestId
}

function pickBestRecording(
  recordings: MbRecording[],
  wantTitle: string,
  wantArtist: string,
  rawName: string,
): MbRecording | undefined {
  const normWantTitle = normalizeForMatch(wantTitle)
  const wantsSpecial = /\b(?:live|remix|karaoke|instrumental|demo|acoustic)\b/i.test(rawName)

  let best: MbRecording | undefined
  let bestScore = -Infinity

  for (const rec of recordings) {
    if (!rec.title) continue
    const artistScore = wantArtist ? artistMatchScore(rec['artist-credit'], wantArtist) : 0
    // Never let a wrong artist win when the user specified an artist.
    if (wantArtist && artistScore < 0) continue

    const normCandTitle = normalizeForMatch(rec.title)
    let titleScore = -80
    if (normCandTitle === normWantTitle) titleScore = 240
    else if (normCandTitle && normWantTitle && (normCandTitle.includes(normWantTitle) || normWantTitle.includes(normCandTitle))) {
      titleScore = 120
    }

    let releaseScore = 0
    if (rec.releases?.length) {
      releaseScore = Math.max(...rec.releases.map(scoreRelease))
    }

    let noisePenalty = 0
    if (!wantsSpecial) {
      const text = `${rec.title} ${rec.disambiguation ?? ''}`
      if (/\b(?:live|remix|karaoke|demo|tribute|cover)\b/i.test(text)) noisePenalty -= 45
    }

    const mbScore = typeof rec.score === 'number' && Number.isFinite(rec.score) ? rec.score : 0
    const total = artistScore + titleScore + releaseScore + mbScore + noisePenalty
    if (total > bestScore) {
      bestScore = total
      best = rec
    }
  }
  return best
}

const GENRE_TRANSLATIONS: Record<string, string> = {
  'pop': 'Pop',
  'dance-pop': 'Pop dançante',
  'dance pop': 'Pop dançante',
  'synth-pop': 'Synth-pop',
  'synthpop': 'Synth-pop',
  'electropop': 'Pop eletrônico',
  'indie pop': 'Indie pop',
  'art pop': 'Art pop',
  'pop rock': 'Pop rock',
  'rock': 'Rock',
  'alternative rock': 'Rock alternativo',
  'indie rock': 'Indie rock',
  'classic rock': 'Rock clássico',
  'hard rock': 'Hard rock',
  'soft rock': 'Rock leve',
  'progressive rock': 'Rock progressivo',
  'psychedelic rock': 'Rock psicodélico',
  'acoustic rock': 'Rock acústico',
  'punk': 'Punk',
  'punk rock': 'Punk rock',
  'pop punk': 'Pop punk',
  'post-punk': 'Pós-punk',
  'metal': 'Metal',
  'heavy metal': 'Heavy metal',
  'hip hop': 'Hip hop',
  'hip-hop': 'Hip hop',
  'rap': 'Rap',
  'trap': 'Trap',
  'electronic': 'Eletrônica',
  'electronica': 'Eletrônica',
  'edm': 'Eletrônica (EDM)',
  'dance': 'Dance',
  'disco': 'Disco',
  'house': 'House',
  'deep house': 'Deep house',
  'tech house': 'Tech house',
  'techno': 'Techno',
  'trance': 'Trance',
  'drum and bass': 'Drum and bass',
  'dnb': 'Drum and bass',
  'dubstep': 'Dubstep',
  'ambient': 'Ambiente',
  'chillout': 'Chillout',
  'chill': 'Chillout',
  'lo-fi': 'Lo-fi',
  'lofi': 'Lo-fi',
  'jazz': 'Jazz',
  'smooth jazz': 'Jazz suave',
  'blues': 'Blues',
  'soul': 'Soul',
  'neo soul': 'Neo soul',
  'neo-soul': 'Neo soul',
  'funk': 'Funk',
  'funk carioca': 'Funk carioca',
  'baile funk': 'Funk carioca',
  'r&b': 'R&B',
  'rnb': 'R&B',
  'contemporary r&b': 'R&B',
  'folk': 'Folk',
  'country': 'Country',
  'latin': 'Latina',
  'latin pop': 'Pop latino',
  'reggaeton': 'Reggaeton',
  'salsa': 'Salsa',
  'classical': 'Música clássica',
  'samba': 'Samba',
  'pagode': 'Pagode',
  'mpb': 'MPB',
  'bossa nova': 'Bossa nova',
  'forro': 'Forró',
  'forró': 'Forró',
  'sertanejo': 'Sertanejo',
  'axe': 'Axé',
  'axé': 'Axé',
  'reggae': 'Reggae',
  'ska': 'Ska',
  'gospel': 'Gospel',
  'acoustic': 'Acústico',
  'soundtrack': 'Trilha sonora',
  'k-pop': 'K-pop',
  'kpop': 'K-pop',
  'j-pop': 'J-pop',
  'jpop': 'J-pop',
  'afrobeat': 'Afrobeat',
  'afrobeats': 'Afrobeat',
  'indie': 'Indie',
  'alternative': 'Alternativo',
  'ballad': 'Balada',
  'brazilian': 'Música brasileira',
}

const NOISE_TAGS = new Set([
  'seen live', 'favorite', 'favorites', 'favourite', 'favourites', 'my music', 'spotify',
  'check out', 'albums i own', 'fixme', 'clean', 'explicit', 'amg', 'allmusic', 'under 2000 listeners',
  'music', 'song', 'songs', 'track', 'single', 'album',
])

/** Translates well-known MusicBrainz genres to Brazilian Portuguese while preserving unknown tags cleanly. */
export function translateGenre(raw: string): string {
  const cleaned = raw.trim().replace(/\s+/g, ' ')
  if (!cleaned) return ''
  const lower = cleaned.toLowerCase()
  const translated = GENRE_TRANSLATIONS[lower]
  if (translated) return translated
  if (cleaned === lower) {
    return cleaned.charAt(0).toUpperCase() + cleaned.slice(1)
  }
  return cleaned
}

function isUsableTag(raw: string): boolean {
  const lower = raw.trim().toLowerCase().replace(/\s+/g, ' ')
  if (!lower || lower.length < 2) return false
  if (/^\d{4}s?$/.test(lower)) return false
  if (NOISE_TAGS.has(lower)) return false
  return true
}

function collectLabels(sources: (MbTag[] | undefined)[], limit: number, excludeKeys = new Set<string>()): string[] {
  const weighted = new Map<string, { raw: string, weight: number }>()
  for (const list of sources) {
    for (const item of list ?? []) {
      const raw = item.name?.trim()
      if (!raw || !isUsableTag(raw)) continue
      const count = typeof item.count === 'number' && Number.isFinite(item.count) ? item.count : 1
      if (count < 0) continue
      const label = translateGenre(raw)
      const key = label.toLowerCase()
      if (excludeKeys.has(key)) continue
      const prev = weighted.get(key)
      if (!prev) {
        weighted.set(key, { raw: label, weight: count })
      } else {
        prev.weight += count
      }
    }
  }
  return [...weighted.values()]
    .sort((a, b) => b.weight - a.weight)
    .slice(0, limit)
    .map(entry => entry.raw)
}

function collectReleases(releases?: MbRelease[]): { releases: string[], releaseDate?: string } {
  if (!releases?.length) return { releases: [] }
  const sorted = [...releases].sort((a, b) => scoreRelease(b) - scoreRelease(a))
  const seen = new Set<string>()
  const titles: string[] = []
  let earliestDate: string | undefined

  for (const rel of sorted) {
    const title = rel.title?.trim()
    if (title) {
      const key = title.toLowerCase()
      if (!seen.has(key) && titles.length < MAX_RELEASES) {
        seen.add(key)
        titles.push(title)
      }
    }
    const date = rel.date?.trim()
    if (date && /^\d{4}/.test(date)) {
      if (!earliestDate || date < earliestDate) earliestDate = date
    }
  }
  return { releases: titles, releaseDate: earliestDate }
}

type VibeFamily = {
  pattern: RegExp
  phrase: string
}

const VIBE_FAMILIES: VibeFamily[] = [
  { pattern: /\b(?:house|techno|trance|edm|eletrônica|electronic|disco|dance|pop dançante|reggaeton|axé|drum and bass|dubstep|club)\b/i, phrase: 'dançante e animada' },
  { pattern: /\b(?:metal|heavy metal|punk|hard rock|grunge)\b/i, phrase: 'pesada e intensa' },
  { pattern: /\b(?:hip hop|rap|trap|funk carioca|funk)\b/i, phrase: 'com batida marcante' },
  { pattern: /\b(?:jazz|bossa nova|soul|neo soul|r&b|blues)\b/i, phrase: 'suave e envolvente' },
  { pattern: /\b(?:ambiente|ambient|lo-fi|chillout|música clássica|classical|acústico|acoustic|folk|balada|ballad)\b/i, phrase: 'tranquila e intimista' },
  { pattern: /\b(?:samba|pagode|mpb|forró|sertanejo|reggae|latina|pop latino|salsa|afrobeat)\b/i, phrase: 'calorosa e com balanço' },
  { pattern: /\b(?:rock)\b/i, phrase: 'intensa e marcante' },
  { pattern: /\b(?:pop|synth-pop|indie|alternativo|k-pop|j-pop)\b/i, phrase: 'leve e fácil de acompanhar' },
]

/**
 * Derives a short, honest vibe estimate in Portuguese from genre/tag families and optional BPM.
 * Never invents facts when no genres or tags exist.
 */
export function describeVibe(genres: string[], tags: string[], bpm?: number): string {
  const combined = [...genres, ...tags].map(s => s.trim()).filter(Boolean)
  if (combined.length === 0) return NO_GENRES_MESSAGE

  const joined = combined.join(' · ')
  const matched = VIBE_FAMILIES.find(family => family.pattern.test(joined))
  const hasBpm = typeof bpm === 'number' && Number.isFinite(bpm) && bpm > 0
  const tempoLabel = hasBpm
    ? (bpm < 90 ? 'mais calma' : bpm <= 120 ? 'moderada' : 'mais agitada')
    : undefined

  if (hasBpm && tempoLabel) {
    const rounded = Math.round(bpm)
    if (matched) {
      return `Estimativa pelas tags e pelo andar (~${rounded} BPM): pegada ${tempoLabel}, ${matched.phrase}.`
    }
    return `Estimativa pelas tags e pelo andar (~${rounded} BPM): pegada ${tempoLabel}.`
  }

  if (matched) {
    return `Estimativa pelas tags: pegada ${matched.phrase}.`
  }
  return `Estimativa pelas tags cadastradas: estilo próximo de ${combined.slice(0, 2).join(' e ')}.`
}

async function runMusicBrainzLookup(
  title: string,
  artist: string,
  rawName: string,
  fetchImpl: typeof fetch,
  waits: number[],
  timeoutMs: number,
  signal: AbortSignal,
): Promise<{ status: 'found', info: StoredSongInfo } | { status: 'none' } | { status: 'error', message: string }> {
  let requestsUsed = 0

  const q = artist
    ? `recording:"${escapeLucene(title)}" AND artist:"${escapeLucene(artist)}"`
    : `recording:"${escapeLucene(title)}"`
  const searchUrl = `https://musicbrainz.org/ws/2/recording/?query=${encodeURIComponent(q)}&fmt=json&limit=5`

  requestsUsed++
  const searchRes = await rateLimitedFetch(searchUrl, fetchImpl, waits, timeoutMs, signal)
  if (!searchRes || !searchRes.ok) {
    return { status: 'error', message: SONG_INFO_ERROR_MESSAGE }
  }

  let recordings: MbRecording[] = []
  try {
    const json = await searchRes.json() as { recordings?: MbRecording[] }
    recordings = Array.isArray(json.recordings) ? json.recordings : []
  } catch {
    return { status: 'error', message: SONG_INFO_ERROR_MESSAGE }
  }

  const best = pickBestRecording(recordings, title, artist, rawName)
  if (!best) return { status: 'none' }

  let detail: MbRecording | undefined
  if (best.id && requestsUsed < MAX_REQUESTS_PER_SEARCH) {
    requestsUsed++
    const lookupUrl = `https://musicbrainz.org/ws/2/recording/${encodeURIComponent(best.id)}?inc=genres+tags+artist-credits+releases+release-groups&fmt=json`
    const lookupRes = await rateLimitedFetch(lookupUrl, fetchImpl, waits, timeoutMs, signal)
    if (lookupRes?.ok) {
      try {
        detail = await lookupRes.json() as MbRecording
      } catch {
        detail = undefined
      }
    } else if (!lookupRes || lookupRes.status >= 500 || lookupRes.status === 429) {
      // If lookup failed transiently and the search result itself has no tags, surface an error so the user can retry.
      if (!(best.tags?.length || best.genres?.length)) {
        return { status: 'error', message: SONG_INFO_ERROR_MESSAGE }
      }
    }
  }

  const mergedReleases = detail?.releases?.length ? detail.releases : best.releases
  let genres = collectLabels([detail?.genres, best.genres], MAX_GENRES)
  const genreKeys = new Set(genres.map(g => g.toLowerCase()))
  let tags = collectLabels([detail?.tags, best.tags], MAX_TAGS, genreKeys)

  // Only do a 3rd request (release-group lookup) when genres are missing and tags are scarce.
  if (genres.length === 0 && tags.length < 2 && requestsUsed < MAX_REQUESTS_PER_SEARCH) {
    const rgId = pickPrimaryReleaseGroupId(mergedReleases)
    if (rgId) {
      requestsUsed++
      const rgUrl = `https://musicbrainz.org/ws/2/release-group/${encodeURIComponent(rgId)}?inc=genres+tags&fmt=json`
      const rgRes = await rateLimitedFetch(rgUrl, fetchImpl, waits, timeoutMs, signal)
      if (rgRes?.ok) {
        try {
          const rg = await rgRes.json() as MbReleaseGroup
          genres = collectLabels([detail?.genres, best.genres, rg.genres], MAX_GENRES)
          const updatedGenreKeys = new Set(genres.map(g => g.toLowerCase()))
          tags = collectLabels([detail?.tags, best.tags, rg.tags], MAX_TAGS, updatedGenreKeys)
        } catch {
          // Keep recording data even if release-group JSON fails to parse.
        }
      }
    }
  }

  const mbid = detail?.id ?? best.id
  const resolvedTitle = detail?.title?.trim() || best.title?.trim() || title
  const resolvedArtist = formatArtistCredit(detail?.['artist-credit']) ?? formatArtistCredit(best['artist-credit'])
  const { releases, releaseDate: earliestReleaseDate } = collectReleases(mergedReleases)
  const releaseDate = detail?.['first-release-date']?.trim() || best['first-release-date']?.trim() || earliestReleaseDate
  const sourceUrl = mbid
    ? `https://musicbrainz.org/recording/${encodeURIComponent(mbid)}`
    : `https://musicbrainz.org/search?query=${encodeURIComponent(title)}&type=recording`

  return {
    status: 'found',
    info: {
      title: resolvedTitle,
      artist: resolvedArtist,
      genres,
      tags,
      releases,
      releaseDate,
      sourceUrl,
      mbid,
    },
  }
}

function finalizeResult(
  raw: { status: 'found', info: StoredSongInfo } | { status: 'none' } | { status: 'error', message: string },
  bpm?: number,
): SongInfoResult {
  if (raw.status !== 'found') return raw
  return {
    status: 'found',
    info: {
      ...raw.info,
      vibe: describeVibe(raw.info.genres, raw.info.tags, bpm),
    },
  }
}

/**
 * Queries MusicBrainz public API by track name (and optional artist) to return genres, tags, releases and a vibe estimate.
 * Respects a shared ~1 req/s queue, caches hits (30d) and misses (7d) in localStorage, and never throws on network/server failures.
 */
export async function fetchSongInfo(
  query: SongInfoQuery,
  options?: FetchSongInfoOptions,
): Promise<SongInfoResult> {
  if (options?.signal?.aborted) throw abortError()

  const title = cleanSongQuery(query.name)
  if (!title) return { status: 'none' }
  const artist = query.artist ? cleanSongQuery(query.artist) : ''
  const key = normalizeCacheKey(title, artist)

  const cached = getCached(key, Date.now())
  if (cached) return finalizeResult(cached, query.bpm)

  const allowNetwork = options?.allowNetwork ?? networkEnabled
  if (!allowNetwork) return { status: 'none' }

  const fetchImpl = options?.fetchImpl ?? globalThis.fetch
  if (typeof fetchImpl !== 'function') {
    return { status: 'error', message: SONG_INFO_ERROR_MESSAGE }
  }

  const waits = options?.retryWaits ?? DEFAULT_RETRY_WAITS_MS
  const timeoutMs = options?.timeoutMs ?? DEFAULT_TIMEOUT_MS
  const callerSignal = options?.signal

  let entry = inflight.get(key)
  if (!entry || entry.fetchImpl !== fetchImpl) {
    const controller = new AbortController()
    const promise = runMusicBrainzLookup(title, artist, query.name, fetchImpl, waits, timeoutMs, controller.signal)
      .then(result => {
        if (result.status === 'found' || result.status === 'none') {
          setCached(key, result, Date.now())
        }
        return result
      })
      .finally(() => {
        if (inflight.get(key)?.controller === controller) {
          inflight.delete(key)
        }
      })
    entry = { fetchImpl, controller, waiters: 0, promise }
    inflight.set(key, entry)
  }

  const activeEntry = entry
  activeEntry.waiters++

  try {
    if (!callerSignal) {
      return finalizeResult(await activeEntry.promise, query.bpm)
    }

    const result = await new Promise<Awaited<typeof activeEntry.promise>>((resolve, reject) => {
      const onAbort = () => {
        activeEntry.waiters = Math.max(0, activeEntry.waiters - 1)
        if (activeEntry.waiters === 0) {
          activeEntry.controller.abort()
          if (inflight.get(key) === activeEntry) inflight.delete(key)
        }
        reject(abortError())
      }
      if (callerSignal.aborted) {
        onAbort()
        return
      }
      callerSignal.addEventListener('abort', onAbort, { once: true })
      activeEntry.promise.then(
        value => {
          callerSignal.removeEventListener('abort', onAbort)
          activeEntry.waiters = Math.max(0, activeEntry.waiters - 1)
          resolve(value)
        },
        error => {
          callerSignal.removeEventListener('abort', onAbort)
          activeEntry.waiters = Math.max(0, activeEntry.waiters - 1)
          reject(error)
        },
      )
    })
    return finalizeResult(result, query.bpm)
  } catch (error) {
    if (callerSignal?.aborted || (error instanceof DOMException && error.name === 'AbortError' && callerSignal?.aborted)) {
      throw abortError()
    }
    return { status: 'error', message: SONG_INFO_ERROR_MESSAGE }
  }
}
