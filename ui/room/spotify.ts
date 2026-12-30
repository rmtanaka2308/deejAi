// Spotify OAuth 2.0 PKCE client (no client secret) for album cover fallback (#269).

export const SPOTIFY_REDIRECT_URI = 'http://127.0.0.1:43821/callback'

type SpotifyAuth = {
  clientId: string
  accessToken: string
  refreshToken?: string
  expiresAt: number
}

const AUTH_KEY = 'deejai.spotify.auth.v1'
const CLIENT_ID_KEY = 'deejai.spotify.clientId.v1'

const listeners = new Set<() => void>()
let authVersion = 0

function emit() {
  ++authVersion
  for (const fn of listeners) fn()
}

export function subscribeSpotify(fn: () => void) {
  listeners.add(fn)
  return () => { listeners.delete(fn) }
}

export function spotifySnapshot() { return authVersion }

function readAuth(): SpotifyAuth | undefined {
  try {
    const raw = localStorage.getItem(AUTH_KEY)
    if (!raw) return undefined
    const parsed = JSON.parse(raw) as Partial<SpotifyAuth>
    if (parsed?.clientId && parsed?.accessToken && typeof parsed.expiresAt === 'number')
      return parsed as SpotifyAuth
  } catch { /* ignore */ }
  return undefined
}

function writeAuth(auth?: SpotifyAuth) {
  try {
    if (auth) localStorage.setItem(AUTH_KEY, JSON.stringify(auth))
    else localStorage.removeItem(AUTH_KEY)
  } catch { /* ignore */ }
  emit()
}

export function getSpotifyClientId(): string {
  try { return localStorage.getItem(CLIENT_ID_KEY) ?? readAuth()?.clientId ?? '' } catch { return '' }
}

export function setSpotifyClientId(clientId: string) {
  try { localStorage.setItem(CLIENT_ID_KEY, clientId.trim()) } catch { /* ignore */ }
  emit()
}

export function isSpotifyConnected(): boolean {
  const auth = readAuth()
  return !!auth && (auth.expiresAt > Date.now() || !!auth.refreshToken)
}

export function disconnectSpotify() {
  writeAuth(undefined)
}

function base64Url(bytes: Uint8Array): string {
  let binary = ''
  for (const b of bytes) binary += String.fromCharCode(b)
  return btoa(binary).replace(/\+/g, '-').replace(/\//g, '_').replace(/=+$/, '')
}

function randomString(length: number): string {
  const bytes = new Uint8Array(length)
  crypto.getRandomValues(bytes)
  return base64Url(bytes).slice(0, length)
}

async function pkceChallenge(verifier: string): Promise<string> {
  const data = new TextEncoder().encode(verifier)
  const digest = await crypto.subtle.digest('SHA-256', data)
  return base64Url(new Uint8Array(digest))
}

/**
 * Starts Spotify OAuth PKCE in the system browser using the local loopback callback on 127.0.0.1:43821.
 * No client secret is ever used or stored.
 */
export async function connectSpotify(clientId: string, signal?: AbortSignal): Promise<{ ok: true } | { ok: false, error: string }> {
  const id = clientId.trim()
  if (!id) return { ok: false, error: 'Informe o Client ID do seu app no Spotify.' }
  setSpotifyClientId(id)

  const verifier = randomString(64)
  const challenge = await pkceChallenge(verifier)
  const state = randomString(24)

  const started = await fetch(`/spotify/oauth/start?state=${encodeURIComponent(state)}`, { signal })
  if (!started.ok) return { ok: false, error: 'Não foi possível abrir a porta local 43821 para o login.' }

  const params = new URLSearchParams({
    client_id: id,
    response_type: 'code',
    redirect_uri: SPOTIFY_REDIRECT_URI,
    code_challenge_method: 'S256',
    code_challenge: challenge,
    state,
  })
  window.open(`https://accounts.spotify.com/authorize?${params.toString()}`, '_blank')

  // Poll the local loopback receiver for up to 3 minutes.
  const deadline = Date.now() + 180_000
  let code: string | undefined
  while (Date.now() < deadline) {
    if (signal?.aborted) return { ok: false, error: 'Login cancelado.' }
    await new Promise(r => setTimeout(r, 600))
    const poll = await fetch(`/spotify/oauth/code?state=${encodeURIComponent(state)}`, { signal })
    if (!poll.ok) continue
    const data = await poll.json() as { code?: string, error?: string, pending?: boolean }
    if (data.error) return { ok: false, error: 'Login recusado no Spotify.' }
    if (data.code) { code = data.code; break }
  }
  if (!code) return { ok: false, error: 'Tempo esgotado aguardando o login no navegador.' }

  const body = new URLSearchParams({
    client_id: id,
    grant_type: 'authorization_code',
    code,
    redirect_uri: SPOTIFY_REDIRECT_URI,
    code_verifier: verifier,
  })
  const tokenRes = await fetch('https://accounts.spotify.com/api/token', {
    method: 'POST',
    headers: { 'Content-Type': 'application/x-www-form-urlencoded' },
    body: body.toString(),
    signal,
  })
  if (!tokenRes.ok) return { ok: false, error: 'O Spotify recusou o código. Confira o Client ID e a Redirect URI.' }
  const token = await tokenRes.json() as { access_token?: string, refresh_token?: string, expires_in?: number }
  if (!token.access_token) return { ok: false, error: 'Resposta inválida do Spotify.' }
  writeAuth({
    clientId: id,
    accessToken: token.access_token,
    refreshToken: token.refresh_token,
    expiresAt: Date.now() + Math.max(60, (token.expires_in ?? 3600) - 60) * 1000,
  })
  return { ok: true }
}

async function refreshAccessToken(auth: SpotifyAuth, fetchImpl: typeof fetch): Promise<string | undefined> {
  if (!auth.refreshToken) return undefined
  try {
    const body = new URLSearchParams({
      client_id: auth.clientId,
      grant_type: 'refresh_token',
      refresh_token: auth.refreshToken,
    })
    const res = await fetchImpl('https://accounts.spotify.com/api/token', {
      method: 'POST',
      headers: { 'Content-Type': 'application/x-www-form-urlencoded' },
      body: body.toString(),
    })
    if (!res.ok) {
      if (res.status === 400 || res.status === 401) writeAuth(undefined)
      return undefined
    }
    const token = await res.json() as { access_token?: string, refresh_token?: string, expires_in?: number }
    if (!token.access_token) return undefined
    const next: SpotifyAuth = {
      clientId: auth.clientId,
      accessToken: token.access_token,
      refreshToken: token.refresh_token ?? auth.refreshToken,
      expiresAt: Date.now() + Math.max(60, (token.expires_in ?? 3600) - 60) * 1000,
    }
    writeAuth(next)
    return next.accessToken
  } catch {
    return undefined
  }
}

export async function getSpotifyAccessToken(fetchImpl: typeof fetch = globalThis.fetch): Promise<string | undefined> {
  const auth = readAuth()
  if (!auth) return undefined
  if (auth.expiresAt > Date.now()) return auth.accessToken
  return refreshAccessToken(auth, fetchImpl)
}

/** Searches Spotify Web API for a track's album cover (~300px). Returns undefined if disconnected or not found. */
export async function searchSpotifyCover(
  title: string,
  artist?: string,
  fetchImpl: typeof fetch = globalThis.fetch,
): Promise<string | undefined> {
  const token = await getSpotifyAccessToken(fetchImpl)
  if (!token) return undefined
  const q = artist ? `track:${title} artist:${artist}` : title
  try {
    const url = `https://api.spotify.com/v1/search?q=${encodeURIComponent(q)}&type=track&limit=3`
    const res = await fetchImpl(url, { headers: { Authorization: `Bearer ${token}`, Accept: 'application/json' } })
    if (!res.ok) return undefined
    const json = await res.json() as {
      tracks?: { items?: { album?: { images?: { url?: string, width?: number }[] } }[] }
    }
    const items = json.tracks?.items ?? []
    for (const item of items) {
      const images = item.album?.images ?? []
      if (!images.length) continue
      // Prefer ~300px image (usually index 1), falling back to the first available image.
      const medium = images.find(img => img.url && img.width && img.width >= 200 && img.width <= 400)
      const chosen = medium?.url ?? images[0]?.url
      if (chosen) return chosen
    }
  } catch { /* ignore */ }
  return undefined
}
