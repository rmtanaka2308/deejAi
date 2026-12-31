// Choosing where the mashup ends by the lyrics of the voice, and how long it is.
import { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, beforeEach, expect, it, vi } from 'vitest'
import type { Request } from '../contract.generated'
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

// Only what React needs to draw and keep the state. What the screen says comes from the props.
const focused: string[] = []
const events = { addEventListener() {}, removeEventListener() {} }
const element = (tagName: string): object => ({
  ...events, nodeType: 1, tagName, ownerDocument: page, style: {}, options: [],
  appendChild() {}, insertBefore() {}, removeChild() {}, setAttribute() {}, removeAttribute() {},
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

async function open(given: { songs?: Song[], pairs?: MashupPair[] } = {}) {
  const root = createRoot(element('DIV') as Element), asked: RoomAction[] = []
  let shown = { songs, pairs, ...given }
  // A new `say` draws everything again, so `made` has only what is on the screen.
  const draw = () => {
    made.length = 0
    act(() => root.render(<MashupChoice {...shown} act={action => asked.push(action)} say={() => {}} />))
  }
  const settle = () => act(async () => { await vi.advanceTimersByTimeAsync(5000) })
  unmount = () => act(() => root.unmount())
  draw()
  await settle()
  const find = (type: string, name: string) => {
    draw()
    return made.find(({ type: own, props }) => own === type && (props['aria-label'] ?? words(props.children)).trim() === name)?.props
  }
  const lines = () => find('select', 'Terminar depois de')
  return {
    find, lines, settle,
    get text() {
      draw()
      return made.filter(({ type }) => ['p', 'small'].includes(type as string)).map(({ props }) => words(props.children)).join(' | ')
    },
    options: () => (lines()!.children as any[]).flat().map(({ props }) => ({ text: words(props.children), disabled: !!props.disabled })),
    async press(name: string) { const { onClick } = find('button', name)!; await act(async () => onClick({})); await settle() },
    async choose(list: string, value: string) {
      const { onChange } = find('select', list)!
      await act(async () => onChange({ target: { value } }))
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

it('sends nothing to LRCLIB before the person agrees, and then looks for the lyrics of the voice', async () => {
  const fetch = answers({ syncedLyrics: synced })
  vi.stubGlobal('fetch', fetch)
  const choice = await open()
  expect(choice.text).toContain('envia nome, autor e duração')
  expect(choice.lines()).toBeUndefined()
  expect(fetch).not.toHaveBeenCalled()
  expect(choice.accept()).toEqual([plain])
  await choice.press('Ativar letras')
  expect(isLyricsEnabled()).toBe(true)
  expect(fetch).toHaveBeenCalledOnce()
  expect(new URL(fetch.mock.calls[0][0]).searchParams.get('track_name')).toBe('Mare')
  // The button left, and the focus went to the list.
  expect(focused).toEqual(['select'])
  expect(choice.options()).toHaveLength(5)
})

it('ends where the line after the chosen one starts, and can go back to the choice of the app', async () => {
  setLyricsEnabled(true)
  vi.stubGlobal('fetch', answers({ syncedLyrics: synced }))
  const choice = await open()
  expect(choice.text).toContain('Até o fim · duração normal')
  await choice.choose('Terminar depois de', '1')
  expect(choice.accept()).toEqual([{ ...plain, voiceEndSeconds: 25.5 }])
  expect(choice.lines()!.value).toBe(1)
  expect(choice.text).toContain('Vai até a linha «Segunda» (00:12) · cerca de 25 s')
  await choice.press('Limpar escolha')
  expect(choice.accept()).toEqual([plain])
  expect(focused).toEqual(['select'])
  await choice.choose('Terminar depois de', '2')
  await choice.choose('Terminar depois de', '')
  expect(choice.accept()).toEqual([plain])
})

it('ends the last line with the song, or a little after it when nobody knows how long the song is', async () => {
  setLyricsEnabled(true)
  vi.stubGlobal('fetch', answers({ syncedLyrics: synced }))
  const choice = await open()
  await choice.choose('Terminar depois de', '3')
  expect(choice.accept()).toEqual([{ ...plain, voiceEndSeconds: 60 }])
  await choice.show({ songs: [{ ...songs[0], seconds: undefined }, ...songs.slice(1)] })
  // Another length may bring other lyrics.
  expect(choice.accept()).toEqual([plain])
  await choice.choose('Terminar depois de', '3')
  expect(choice.accept()).toEqual([{ ...plain, voiceEndSeconds: 45.25 }])

  const lines = [{ time: 30, text: 'Um' }, { time: 30, text: 'Dois' }, { time: 50, text: 'Três' }]
  expect(sungLines(lines).map(({ end }) => end)).toEqual([50, 50, 54])
  expect(sungLines(lines, 40).map(({ text, end }) => [text, end])).toEqual([['Um', 40], ['Dois', 40]])
})

it('asks for a short mashup only when the person chooses it', async () => {
  const choice = await open()
  await choice.press('Curto')
  expect(choice.find('button', 'Curto')!['aria-checked']).toBe(true)
  expect(choice.text).toContain('Até o fim · duração curta')
  expect(choice.accept()).toEqual([{ ...plain, short: true }])
  await choice.press('Normal')
  expect(choice.accept()).toEqual([plain])
})

it('forgets the end when the voice changes or another suggestion is chosen', async () => {
  setLyricsEnabled(true)
  vi.stubGlobal('fetch', answers({ syncedLyrics: synced }))
  const choice = await open()
  await choice.choose('Terminar depois de', '2')
  // Another base keeps the voice, and so the end.
  await choice.choose('Escolher base', 'c')
  expect(choice.accept()).toEqual([{ ...plain, baseId: 'c', voiceEndSeconds: 41.25 }])
  await choice.choose('Escolher voz', 'b')
  expect(choice.accept()).toEqual([{ ...plain, voiceId: 'b', baseId: 'c' }])
  await choice.choose('Escolher voz', 'a')
  expect(choice.accept()).toEqual([{ ...plain, baseId: 'c' }])
  await choice.choose('Terminar depois de', '2')
  await choice.press('Escolher Maré sobre Lume')
  expect(choice.accept()).toEqual([plain])
})

it('does not offer an end that leaves less than 20 seconds', async () => {
  setLyricsEnabled(true)
  vi.stubGlobal('fetch', answers({ syncedLyrics: synced }))
  expect((await open()).options()).toEqual([
    { text: 'Até o fim (o app escolhe)', disabled: false },
    { text: '00:05 · Primeira (Curto demais para o mashup)', disabled: true },
    { text: '00:12 · Segunda', disabled: false },
    { text: '00:25 · Terceira', disabled: false },
    { text: '00:41 · Quarta', disabled: false },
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
  expect(choice.options()).toHaveLength(5)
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
