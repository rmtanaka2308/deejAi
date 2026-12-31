// Choosing where the mashup ends via the visual mini-timeline bar, highlighted synced lyrics, and voice slice preview.
import { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, beforeEach, expect, it, vi } from 'vitest'
import type { Request } from '../contract.generated'
import type { AudioOutputsState, CueSliceRequest } from './audioCue'
import { createRoom } from './connection'
import { isLyricsEnabled, resetLyricsRateLimitForTests, setLyricsEnabled, sungLines } from './lyrics'
import { MashupChoice } from './Mashup'
import type { MashupPair, RoomAction, Song } from './state'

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

// Minimal fake DOM so React keeps state and focus calls are recorded.
const focused: string[] = []
const events = { addEventListener() {}, removeEventListener() {} }
const element = (tagName: string): object => ({
  ...events, nodeType: 1, tagName, ownerDocument: page, style: {}, options: [],
  appendChild() {}, insertBefore() {}, removeChild() {}, setAttribute() {}, removeAttribute() {},
  getBoundingClientRect: () => ({ left: 0, width: 200, top: 0, height: 24, right: 200, bottom: 24 }),
  focus() { focused.push(tagName) },
})
const page = {
  ...events, nodeType: 9, activeElement: null, visibilityState: 'visible',
  createElement: element, createElementNS: (_: string, tagName: string) => element(tagName),
  createTextNode: (nodeValue: string) => ({ nodeValue }),
}

const songs: Song[] = [
  { id: 'a', name: 'Maré', artist: 'Banda Um', seconds: 60 },
  { id: 'b', name: 'Lume', artist: 'Banda Dois', seconds: 90 },
  { id: 'c', name: 'Cais', artist: 'Banda Três' },
]
const pairs: MashupPair[] = [
  { voiceId: 'a', baseId: 'b', reason: 'Mesmo ritmo.' },
  { voiceId: 'a', baseId: 'c', reason: 'Mesmo tom.' },
]
const synced = '[00:05.00]Primeira\n[00:12.00]Segunda\n[00:25.50]Terceira\n[00:41.25]Quarta'
const answers = (body: object) => vi.fn(async (_url: string, _init?: RequestInit) =>
  ({ ok: true, status: 200, headers: new Headers(), json: async () => body }) as Response)

let unmount = () => {}
beforeEach(() => {
  const kept = new Map<string, string>()
  vi.useFakeTimers()
  vi.stubGlobal('localStorage', { getItem: (key: string) => kept.get(key) ?? null, setItem: (key: string, value: string) => kept.set(key, value) })
  vi.stubGlobal('IS_REACT_ACT_ENVIRONMENT', true)
  vi.stubGlobal('window', { HTMLIFrameElement: class {} })
  vi.stubGlobal('document', page)
  vi.stubGlobal('addEventListener', () => {})
  vi.stubGlobal('removeEventListener', () => {})
  resetLyricsRateLimitForTests()
  focused.length = 0
})
afterEach(() => {
  unmount()
  unmount = () => {}
  vi.useRealTimers()
  vi.unstubAllGlobals()
})

function words(node: any): string {
  if (Array.isArray(node)) return node.map(words).join('')
  if (typeof node === 'string' || typeof node === 'number') return String(node)
  return node?.props ? words(node.props.children) : ''
}

type OpenProps = {
  songs?: Song[]
  pairs?: MashupPair[]
  audioState?: AudioOutputsState | null
  onPlayCue?: (request: CueSliceRequest) => Promise<AudioOutputsState | null>
  onStopCue?: () => Promise<AudioOutputsState | null>
}

async function open(given: OpenProps = {}) {
  const root = createRoot(element('DIV') as Element), asked: RoomAction[] = []
  let shown = { songs, pairs, ...given }
  // A fresh `say` renders everything again so `made` contains only the current tree.
  const draw = () => {
    made.length = 0
    act(() => root.render(<MashupChoice {...shown} act={action => asked.push(action)} say={() => {}} />))
  }
  const settle = () => act(async () => { await vi.advanceTimersByTimeAsync(5000) })
  unmount = () => act(() => root.unmount())
  draw()
  await settle()
  const find = (type: string, name: string | RegExp) => {
    draw()
    return made.find(({ type: own, props }) => {
      if (own !== type) return false
      const label = (props['aria-label'] ?? words(props.children)).trim()
      return typeof name === 'string' ? label === name : name.test(label)
    })?.props
  }
  const lyricButtons = () => {
    draw()
    return made
      .filter(({ type, props }) => type === 'button' && typeof props.className === 'string' && props.className.includes('mix-lyric-btn'))
      .map(({ props }) => ({
        props,
        text: words(props.children).trim(),
        disabled: Boolean(props.disabled),
        selected: Boolean(props['aria-pressed']),
        inWindow: String(props.className).includes('in-window'),
      }))
  }
  const slider = () => {
    draw()
    return made.find(({ props }) => props.role === 'slider' && props['aria-label'] === 'Fim do trecho da voz')?.props
  }
  const filterInput = () => {
    draw()
    return made.find(({ type, props }) => type === 'input' && props['aria-label'] === 'Filtrar verso')?.props
  }
  return {
    find, lyricButtons, slider, filterInput, settle,
    get text() {
      draw()
      return made.filter(({ type }) => ['p', 'small'].includes(type as string)).map(({ props }) => words(props.children)).join(' | ')
    },
    async press(name: string | RegExp) {
      const target = find('button', name)
      expect(target, `button matching ${String(name)}`).toBeDefined()
      await act(async () => { await target!.onClick({}) })
      await settle()
    },
    async clickLyric(contains: string) {
      const row = lyricButtons().find(item => item.text.includes(contains))
      expect(row, `lyric containing ${contains}`).toBeDefined()
      await act(async () => { row!.props.onClick({}) })
      await settle()
    },
    async choose(list: string, value: string) {
      const { onChange } = find('select', list)!
      await act(async () => onChange({ target: { value } }))
      await settle()
    },
    async setFilter(value: string) {
      const input = filterInput()
      expect(input, 'filter input').toBeDefined()
      await act(async () => input!.onChange({ target: { value } }))
      await settle()
    },
    async sliderKey(key: string, extra: Record<string, unknown> = {}) {
      const bar = slider()
      expect(bar, 'mini-timeline slider').toBeDefined()
      await act(async () => bar!.onKeyDown({ key, preventDefault() {}, ...extra }))
      await settle()
    },
    async clickTimeline(ratio: number) {
      const bar = slider()
      expect(bar, 'mini-timeline slider').toBeDefined()
      const currentTarget = { getBoundingClientRect: () => ({ left: 0, width: 200 }) }
      await act(async () => bar!.onPointerDown({ button: 0, pointerId: 1, clientX: ratio * 200, currentTarget }))
      await settle()
    },
    async show(next: Partial<typeof shown>) { shown = { ...shown, ...next }; draw(); await settle() },
    accept() {
      asked.length = 0
      find('button', 'Aceitar mashup')!.onClick({})
      return asked.splice(0)
    },
  }
}

const plain = { type: 'makeMashup', voiceId: 'a', baseId: 'b' }

it('sends nothing to LRCLIB before the person agrees, and then loads clickable synced lyrics', async () => {
  const fetch = answers({ syncedLyrics: synced })
  vi.stubGlobal('fetch', fetch)
  const choice = await open()
  expect(choice.text).toContain('envia nome, autor e duração')
  expect(choice.lyricButtons()).toEqual([])
  expect(fetch).not.toHaveBeenCalled()
  expect(choice.accept()).toEqual([plain])

  await choice.press('Ativar letras')
  expect(isLyricsEnabled()).toBe(true)
  expect(fetch).toHaveBeenCalledOnce()
  expect(new URL(fetch.mock.calls[0][0]).searchParams.get('track_name')).toBe('Mare')
  // Focus stays inside the panel after the consent button disappears.
  expect(focused.length).toBeGreaterThan(0)
  expect(choice.lyricButtons()).toHaveLength(4)
})

it('highlights every line inside the [start, end] window, tags start/end, and returns to Automático', async () => {
  setLyricsEnabled(true)
  vi.stubGlobal('fetch', answers({ syncedLyrics: synced }))
  const choice = await open()
  expect(choice.text).toContain('Até o fim (automático) · duração normal')

  // Select "Segunda" (00:12, end 25.5) -> Normal window [0, 25.5] includes Primeira and Segunda.
  await choice.clickLyric('Segunda')
  expect(choice.accept()).toEqual([{ ...plain, voiceEndSeconds: 25.5 }])
  expect(choice.text).toContain('Vai até a linha «Segunda» (00:12)')

  let rows = choice.lyricButtons()
  expect(rows[0]).toMatchObject({ disabled: true, inWindow: true, selected: false })
  expect(rows[0].text).toContain('Curto demais')
  expect(rows[0].text).toContain('Início aprox.')
  expect(rows[1]).toMatchObject({ disabled: false, inWindow: true, selected: true })
  expect(rows[1].text).toContain('Fim do corte')
  expect(rows[2].inWindow).toBe(false)

  // Switch to "Terceira" (end 41.25) with Curto (~20 s -> window [21.25, 41.25]): Segunda and Terceira are highlighted.
  await choice.press('Curto')
  await choice.clickLyric('Terceira')
  expect(choice.accept()).toEqual([{ ...plain, voiceEndSeconds: 41.25, short: true }])
  rows = choice.lyricButtons()
  expect(rows[0].inWindow).toBe(false)
  expect(rows[1].inWindow).toBe(true)
  expect(rows[1].text).toContain('Início aprox.')
  expect(rows[2]).toMatchObject({ inWindow: true, selected: true })
  expect(rows[2].text).toContain('Fim do corte')
  expect(rows[3].inWindow).toBe(false)

  // Return to Automático clears voiceEndSeconds.
  await choice.press('Automático')
  expect(choice.find('button', 'Automático')!['aria-pressed']).toBe(true)
  expect(choice.accept()).toEqual([{ ...plain, short: true }])
})

it('lets the user filter lyrics quickly without breaking selection', async () => {
  setLyricsEnabled(true)
  vi.stubGlobal('fetch', answers({ syncedLyrics: synced }))
  const choice = await open()
  await choice.setFilter('terceira')
  const visible = choice.lyricButtons()
  expect(visible).toHaveLength(1)
  expect(visible[0].text).toContain('Terceira')
  await choice.clickLyric('Terceira')
  expect(choice.accept()).toEqual([{ ...plain, voiceEndSeconds: 41.25 }])
})

it('snaps the mini-timeline bar to synced lyrics, or picks a direct time >= 20s when no lyrics exist', async () => {
  // Without synced lyrics (disabled): clicking at 50% of 60s picks 30s; clicking at 10% (6s) clamps to 20s minimum.
  const noLyrics = await open()
  await noLyrics.clickTimeline(0.5)
  expect(noLyrics.accept()).toEqual([{ ...plain, voiceEndSeconds: 30 }])
  expect(noLyrics.text).toContain('Vai até 00:30')

  await noLyrics.clickTimeline(0.1)
  expect(noLyrics.accept()).toEqual([{ ...plain, voiceEndSeconds: 20 }])

  await noLyrics.sliderKey('ArrowRight', { shiftKey: true })
  expect(noLyrics.accept()).toEqual([{ ...plain, voiceEndSeconds: 25 }])

  // With synced lyrics enabled: clicking at ~40s snaps to Terceira (end 41.25), and ArrowLeft steps to Segunda (25.5).
  setLyricsEnabled(true)
  vi.stubGlobal('fetch', answers({ syncedLyrics: synced }))
  const withLyrics = await open()
  await withLyrics.clickTimeline(40 / 60)
  expect(withLyrics.accept()).toEqual([{ ...plain, voiceEndSeconds: 41.25 }])
  await withLyrics.sliderKey('ArrowLeft')
  expect(withLyrics.accept()).toEqual([{ ...plain, voiceEndSeconds: 25.5 }])
})

it('previews the voice slice via playCueSlice and stops via stopCue, reflecting headphone cue state', async () => {
  const playSpy = vi.fn(async (req: CueSliceRequest): Promise<AudioOutputsState> => ({
    devices: ['Fone USB'],
    mainDevice: '',
    cueDevice: 'Fone USB',
    cueIdle: 'mirror',
    cueVolume: 0.8,
    cuePlaying: {
      songId: req.songId,
      kind: 'voice',
      label: 'Maré',
      startSeconds: req.start ?? 0,
      endSeconds: req.end ?? 60,
      positionSeconds: req.start ?? 0,
    },
  }))
  const stopSpy = vi.fn(async (): Promise<AudioOutputsState> => ({
    devices: ['Fone USB'],
    mainDevice: '',
    cueDevice: 'Fone USB',
    cueIdle: 'mirror',
    cueVolume: 0.8,
    cuePlaying: null,
  }))

  // Without a separate headphone configured, shows "(pausa pista)".
  const choice = await open({
    audioState: { devices: [], mainDevice: '', cueDevice: '', cueIdle: 'mirror', cueVolume: 1, cuePlaying: null },
    onPlayCue: playSpy,
    onStopCue: stopSpy,
  })
  expect(choice.find('button', /Ouvir trecho da voz.*\(pausa pista\)/)).toBeDefined()

  // With a separate headphone configured, shows "(no fone)".
  await choice.show({
    audioState: { devices: ['Fone USB'], mainDevice: '', cueDevice: 'Fone USB', cueIdle: 'mirror', cueVolume: 0.8, cuePlaying: null },
  })
  expect(choice.find('button', /Ouvir trecho da voz.*\(no fone\)/)).toBeDefined()

  await choice.press(/Ouvir trecho da voz/)
  expect(playSpy).toHaveBeenCalledWith({ songId: 'a', start: 30, end: 60, kind: 'voice' })

  // While playing, button switches to "Parar trecho".
  await choice.show({
    audioState: {
      devices: ['Fone USB'],
      mainDevice: '',
      cueDevice: 'Fone USB',
      cueIdle: 'mirror',
      cueVolume: 0.8,
      cuePlaying: { songId: 'a', kind: 'voice', label: 'Maré', startSeconds: 30, endSeconds: 60, positionSeconds: 32 },
    },
  })
  await choice.press('Parar trecho')
  expect(stopSpy).toHaveBeenCalledOnce()
})

it('ends the last line with the song, or a little after it when nobody knows how long the song is', async () => {
  setLyricsEnabled(true)
  vi.stubGlobal('fetch', answers({ syncedLyrics: synced }))
  const choice = await open()
  await choice.clickLyric('Quarta')
  expect(choice.accept()).toEqual([{ ...plain, voiceEndSeconds: 60 }])
  await choice.show({ songs: [{ ...songs[0], seconds: undefined }, ...songs.slice(1)] })
  // Another length may bring other lyrics.
  expect(choice.accept()).toEqual([plain])
  await choice.clickLyric('Quarta')
  expect(choice.accept()).toEqual([{ ...plain, voiceEndSeconds: 45.25 }])

  const lines = [{ time: 30, text: 'Um' }, { time: 30, text: 'Dois' }, { time: 50, text: 'Três' }]
  expect(sungLines(lines).map(({ end }) => end)).toEqual([50, 50, 54])
  expect(sungLines(lines, 40).map(({ text, end }) => [text, end])).toEqual([['Um', 40], ['Dois', 40]])
})

it('asks for a short mashup only when the person chooses it', async () => {
  const choice = await open()
  await choice.press('Curto')
  expect(choice.find('button', 'Curto')!['aria-checked']).toBe(true)
  expect(choice.text).toContain('Até o fim (automático) · duração curta')
  expect(choice.accept()).toEqual([{ ...plain, short: true }])
  await choice.press('Normal')
  expect(choice.accept()).toEqual([plain])
})

it('forgets the end when the voice changes or another suggestion is chosen', async () => {
  setLyricsEnabled(true)
  vi.stubGlobal('fetch', answers({ syncedLyrics: synced }))
  const choice = await open()
  await choice.clickLyric('Terceira')
  // Another base keeps the voice, and so the end.
  await choice.choose('Escolher base', 'c')
  expect(choice.accept()).toEqual([{ ...plain, baseId: 'c', voiceEndSeconds: 41.25 }])
  await choice.choose('Escolher voz', 'b')
  expect(choice.accept()).toEqual([{ ...plain, voiceId: 'b', baseId: 'c' }])
  await choice.choose('Escolher voz', 'a')
  expect(choice.accept()).toEqual([{ ...plain, baseId: 'c' }])
  await choice.clickLyric('Terceira')
  await choice.press('Escolher Maré sobre Lume')
  expect(choice.accept()).toEqual([plain])
})

it('disables lines whose end leaves less than 20 seconds and labels them Curto demais', async () => {
  setLyricsEnabled(true)
  vi.stubGlobal('fetch', answers({ syncedLyrics: synced }))
  const rows = (await open()).lyricButtons()
  expect(rows.map(({ text, disabled }) => ({ hasShortTag: text.includes('Curto demais'), disabled }))).toEqual([
    { hasShortTag: true, disabled: true },
    { hasShortTag: false, disabled: false },
    { hasShortTag: false, disabled: false },
    { hasShortTag: false, disabled: false },
  ])
})

it('still makes the mashup without synced lyrics, without pairs and when the search fails', async () => {
  setLyricsEnabled(true)
  vi.stubGlobal('fetch', answers({ plainLyrics: 'Só o texto' }))
  const choice = await open({ pairs: [] })
  expect(choice.text).toContain('Sem letra sincronizada para escolher o fim')
  expect(choice.accept()).toEqual([plain])
  const broken = vi.fn(async () => { throw new TypeError('offline') })
  vi.stubGlobal('fetch', broken)
  await choice.choose('Escolher voz', 'c')
  expect(choice.text).toContain('Sem conexão com o LRCLIB.')
  expect(choice.accept()).toEqual([{ ...plain, voiceId: 'c' }])
  vi.stubGlobal('fetch', answers({ syncedLyrics: synced }))
  await choice.press('Buscar de novo')
  expect(choice.lyricButtons()).toHaveLength(4)
})

it('sends nothing more after the panel of the lyrics turns them off, and stops the search when it closes', async () => {
  setLyricsEnabled(true)
  let signal: AbortSignal | null | undefined
  const fetch = vi.fn((_: string, init?: RequestInit) => {
    signal = init?.signal
    return new Promise<Response>((_, reject) => signal!.addEventListener('abort', () => reject(new DOMException('', 'AbortError'))))
  })
  vi.stubGlobal('fetch', fetch)
  const choice = await open()
  expect(choice.text).toContain('Buscando a letra…')
  setLyricsEnabled(false)
  await choice.choose('Escolher voz', 'c')
  expect(signal!.aborted).toBe(true)
  expect(fetch).toHaveBeenCalledOnce()
  expect(choice.find('button', 'Ativar letras')).toBeDefined()

  const { onClick } = choice.find('button', 'Ativar letras')!
  await act(async () => onClick({}))
  await act(async () => { await vi.advanceTimersByTimeAsync(2000) })
  expect(fetch).toHaveBeenCalledTimes(2)
  unmount()
  unmount = () => {}
  await vi.advanceTimersByTimeAsync(5000)
  expect(signal!.aborted).toBe(true)
})

it('takes the end and the length to the engine, also when the person tries again', async () => {
  const asked: Request[] = []
  const problems = [{ failed: 'O download falhou.' }, undefined]
  const status = { revision: 1, blocked: {}, queue: songs.map(song => ({ ...song, ready: true })), notices: [], suggestionsOn: true }
  const room = createRoom({
    async send(text: string) {
      const request: Request = JSON.parse(text)
      if (request.op === 'room') asked.push(request)
      return JSON.stringify({ ok: true, revision: 0, canUndo: false, canRedo: false, room: status })
    },
    listen: () => () => {},
  }, async () => problems.shift())
  const leave = room.subscribe(() => {})
  await vi.advanceTimersByTimeAsync(1)
  room.act({ type: 'makeMashup', voiceId: 'a', baseId: 'b', voiceEndSeconds: 25.5, short: true })
  await vi.advanceTimersByTimeAsync(1)
  expect(asked).toEqual([])
  room.act({ type: 'retryNotice', noticeId: room.state()!.notices![0].id })
  await vi.advanceTimersByTimeAsync(1)
  expect(asked).toEqual([{ op: 'room', action: { kind: 'makeMashup', voiceId: 'a', baseId: 'b', voiceEndSeconds: 25.5, short: true } }])
  leave()
})
