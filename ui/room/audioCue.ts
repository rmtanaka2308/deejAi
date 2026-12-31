// Typed client for the local C++ audio output & headphone cue endpoints (app/WebPage.cpp).
// All endpoints use GET + query params and return JSON; every wrapper fails gracefully to null
// so unit tests and standalone browser previews never throw.

export type CueIdleMode = 'mirror' | 'silent'

export type CuePlaying = {
  songId: string
  kind: 'voice' | 'song'
  label: string
  startSeconds: number
  endSeconds: number
  positionSeconds: number
}

export type AudioOutputsState = {
  devices: string[]
  /** Empty string means the system default output. */
  mainDevice: string
  /** Empty string means disabled (no separate headphone output). */
  cueDevice: string
  cueIdle: CueIdleMode
  /** Normalized 0..1 headphone volume. */
  cueVolume: number
  cuePlaying: CuePlaying | null
}

export type AudioConfigPatch = {
  main?: string
  cue?: string
  idle?: CueIdleMode
  vol?: number
}

export type CueSliceRequest = {
  songId: string
  start?: number
  end?: number
  kind?: 'voice' | 'song'
}

export type AudioRequestOptions = {
  signal?: AbortSignal
  fetchImpl?: typeof fetch
}

/** Returns true only when running from an HTTP(S)/WebView origin where local `/audio/*` routes can exist. */
export function canReachLocalAudio(): boolean {
  if (typeof fetch !== 'function' || typeof window === 'undefined') return false
  const origin = window.location?.origin
  return Boolean(origin && origin !== 'null')
}

function parseCuePlaying(raw: unknown): CuePlaying | null {
  if (!raw || typeof raw !== 'object') return null
  const value = raw as Record<string, unknown>
  if (typeof value.songId !== 'string' || !value.songId) return null
  const kind = value.kind === 'voice' ? 'voice' : 'song'
  const label = typeof value.label === 'string' ? value.label : ''
  const startSeconds = typeof value.startSeconds === 'number' && Number.isFinite(value.startSeconds) ? value.startSeconds : 0
  const endSeconds = typeof value.endSeconds === 'number' && Number.isFinite(value.endSeconds) ? value.endSeconds : 0
  const positionSeconds = typeof value.positionSeconds === 'number' && Number.isFinite(value.positionSeconds) ? value.positionSeconds : startSeconds
  return { songId: value.songId, kind, label, startSeconds, endSeconds, positionSeconds }
}

function parseAudioState(raw: unknown): AudioOutputsState | null {
  if (!raw || typeof raw !== 'object') return null
  const value = raw as Record<string, unknown>
  if (!Array.isArray(value.devices)) return null
  const devices = value.devices.filter((item): item is string => typeof item === 'string')
  const mainDevice = typeof value.mainDevice === 'string' ? value.mainDevice : ''
  const cueDevice = typeof value.cueDevice === 'string' ? value.cueDevice : ''
  const cueIdle: CueIdleMode = value.cueIdle === 'silent' ? 'silent' : 'mirror'
  const rawVol = typeof value.cueVolume === 'number' && Number.isFinite(value.cueVolume) ? value.cueVolume : 1
  const cueVolume = Math.max(0, Math.min(1, rawVol))
  const cuePlaying = parseCuePlaying(value.cuePlaying)
  return { devices, mainDevice, cueDevice, cueIdle, cueVolume, cuePlaying }
}

async function requestAudioState(url: string, options?: AudioRequestOptions): Promise<AudioOutputsState | null> {
  const fetchImpl = options?.fetchImpl ?? globalThis.fetch
  if (typeof fetchImpl !== 'function') return null
  try {
    const response = await fetchImpl(url, {
      method: 'GET',
      headers: { Accept: 'application/json' },
      signal: options?.signal,
    })
    if (!response || !response.ok) return null
    const data: unknown = await response.json()
    return parseAudioState(data)
  } catch {
    return null
  }
}

export function fetchAudioState(options?: AudioRequestOptions): Promise<AudioOutputsState | null> {
  return requestAudioState('/audio/state', options)
}

export function updateAudioConfig(
  patch: AudioConfigPatch,
  options?: AudioRequestOptions,
): Promise<AudioOutputsState | null> {
  const params = new URLSearchParams()
  if (patch.main !== undefined) params.set('main', patch.main)
  if (patch.cue !== undefined) params.set('cue', patch.cue)
  if (patch.idle !== undefined) params.set('idle', patch.idle)
  if (patch.vol !== undefined && Number.isFinite(patch.vol)) {
    const clamped = Math.max(0, Math.min(1, patch.vol))
    params.set('vol', String(Math.round(clamped * 100) / 100))
  }
  const query = params.toString()
  return requestAudioState(query ? `/audio/config?${query}` : '/audio/config', options)
}

export function playCueSlice(
  request: CueSliceRequest,
  options?: AudioRequestOptions,
): Promise<AudioOutputsState | null> {
  const params = new URLSearchParams({ songId: request.songId })
  if (request.start !== undefined && Number.isFinite(request.start)) {
    params.set('start', String(Math.max(0, Math.round(request.start * 100) / 100)))
  }
  if (request.end !== undefined && Number.isFinite(request.end)) {
    params.set('end', String(Math.max(0, Math.round(request.end * 100) / 100)))
  }
  if (request.kind) {
    params.set('kind', request.kind)
  }
  return requestAudioState(`/audio/cue/play?${params.toString()}`, options)
}

export function stopCue(options?: AudioRequestOptions): Promise<AudioOutputsState | null> {
  return requestAudioState('/audio/cue/stop', options)
}
