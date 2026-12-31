// Acceptance tests for the piece between the engine and the Sala screen, with a false engine.
import { afterEach, beforeEach, expect, it, vi } from 'vitest'
import type { Transport } from '../commands'
import type { CommandError, Request, Response, RoomReading, RoomSound, RoomStatus } from '../contract.generated'
import { createRoom } from './connection'
import { announcement } from './rules'
import type { RoomAction, RoomState } from './state'
import { askVersion, show } from './testing'

const rate = 48000
const ok = { ok: true, revision: 0, canUndo: false, canRedo: false } as const
const failed = (code: CommandError['code'], message: string): Response =>
  ({ ...ok, ok: false, error: { code, path: 'action', message } })

let page: EventTarget & { visibilityState: string }
beforeEach(() => {
  vi.useFakeTimers()
  page = Object.assign(new EventTarget(), { visibilityState: 'visible' })
  vi.stubGlobal('document', page)
})
afterEach(() => {
  vi.useRealTimers()
  vi.unstubAllGlobals()
})
const pass = (ms = 1) => vi.advanceTimersByTimeAsync(ms)
function look(visibilityState: string) {
  page.visibilityState = visibilityState
  page.dispatchEvent(new Event('visibilitychange'))
}

function deferred() {
  let resolve!: (response: Response) => void
  const promise = new Promise<Response>(done => { resolve = done })
  return { promise, resolve }
}

type Engine = {
  room: RoomStatus
  sample: number
  asked: Request[]
  /** Takes the place of the usual answer. */
  answer(request: Request): Promise<Response> | undefined
  count(op: Request['op']): number
  emit(room: RoomStatus): void
  /** The small event, as the engine writes it. */
  tell(text: string): void
  listeners: Set<{ event: string, receive(text: string): void }>
  transport: Transport
}

function openEngine(room: RoomStatus): Engine {
  const send = (event: string, text: string) =>
    engine.listeners.forEach(listener => listener.event === event && listener.receive(text))
  const engine: Engine = {
    room, sample: 0, asked: [], listeners: new Set(),
    answer: () => undefined,
    count: op => engine.asked.filter(request => request.op === op).length,
    emit(room) {
      engine.room = room
      send('roomChanged', JSON.stringify(room))
    },
    tell: text => send('roomReading', text),
    transport: {
      async send(text) {
        const request: Request = JSON.parse(text)
        engine.asked.push(request)
        const answer: Response = await engine.answer(request) ?? {
          ...ok, ...(request.op === 'room' || request.op === 'readRoom') && { room: engine.room },
          ...request.op === 'readTransport' && { transport: {
            state: engine.room.playback?.state ?? 'stopped', sample: engine.sample, sampleRate: rate, output: 'ready' } },
        }
        return JSON.stringify(answer)
      },
      listen(event, receive) {
        const listener = { event, receive }
        engine.listeners.add(listener)
        return () => { engine.listeners.delete(listener) }
      },
    },
  }
  return engine
}

function openPage(engine: Engine) {
  const room = createRoom(engine.transport)
  const close = room.subscribe(() => {})
  return {
    close, act: room.act,
    get state(): RoomState {
      const state = room.state()
      expect(state, 'the state of the Sala').toBeDefined()
      return state!
    },
  }
}

const song = (id: string) => ({ id, name: id, ready: true })
const queued = (revision: number, ...ids: string[]): RoomStatus =>
  ({ revision, blocked: {}, queue: ids.map(song), notices: [] })
/** A song that plays from the start of its file, always as loud. */
const sound: RoomSound = { mediaId: 'm', startSample: 0, sourceOffsetSamples: 0, speed: 1, volume: [[0, 0]] }
const playing = (revision: number, state: 'stopped' | 'playing' | 'paused' = 'playing'): RoomStatus => ({
  ...queued(revision, 'a', 'b', 'c'), blocked: { undo: 'Este trecho já tocou.' },
  playback: { state, song: { id: 's', name: 'Maré', seconds: 100 }, startSample: 10 * rate, endSample: 110 * rate, changeSample: 107 * rate,
    sound: { ...sound, startSample: 10 * rate } },
  notices: [{ id: 'n', tone: 'info', text: 'Esperando a música.', actions: ['dismiss'] }],
})

it('shows what the engine sent, with the position in seconds', async () => {
  // The same text the engine sends in contract/RoomContractTests.cpp.
  const text = '{"blocked":{"next":"A troca já começou."},"notices":[{"actions":["retry","dismiss"],"id":"n1","text":"Farol.wav não abriu.","tone":"error"},{"actions":["dismiss"],"id":"n2","text":"3 músicas não couberam na fila.","tone":"warning"}],' +
    '"playback":{"changeSample":20688000,"endSample":20832000,"mix":{"endSample":20832000,' +
    '"sound":{"bass":{"belowHz":180,"points":[[20750000,-48],[20774000,0]]},"mediaId":"m2","sourceOffsetSamples":96000,"speed":0.963,"startSample":20700000,"volume":[[20700000,-120],[20832000,-6.25]]},' +
    '"startSample":20688000,"to":{"id":"s2","name":"Lume"},"type":"crossfade"},"song":{"artist":"Nina Sul","bpm":120.5,"id":"s1","name":"Maré","seconds":237},' +
    '"sound":{"mediaId":"m1","sourceOffsetSamples":48000,"speed":1,"startSample":9456000,"volume":[[20688000,-3.5],[20832000,-120]]},"startSample":9456000,"state":"playing"},' +
    '"played":[{"id":"s0","name":"Cais","seconds":200},{"blocked":"Por enquanto, a fila aceita até 100 músicas.","id":"s6","name":"Vento"}],' +
    '"queue":[{"blocked":"A troca para esta música já vai começar.","id":"s3","name":"Brisa","playBlocked":"A troca já começou.","ready":true,"replacesId":"s7","seconds":232},{"id":"s4","name":"pulso.mp3","playBlocked":"Esta música ainda está sendo lida.","reading":{"progress":0.42},"ready":false},{"id":"s5","name":"farol.wav","playBlocked":"Esta música ainda está sendo lida.","ready":false}],"suggestionsOn":true}'
  const sent: RoomStatus = { revision: 1, ...JSON.parse(text) }
  const engine = openEngine(sent)
  engine.sample = 20736000
  const page = openPage(engine)
  await pass()
  const { blocked, played, queue, notices } = sent
  expect(played).toHaveLength(2)
  expect(page.state).toEqual({
    blocked, played, queue, notices, suggestionsOn: true,
    playback: {
      state: 'playing', song: sent.playback!.song, position: 235, fileTime: 236, length: 237, change: 234,
      // The incoming clip starts 250 ms after the change, two seconds into its source file.
      mix: { to: { id: 's2', name: 'Lume' }, transition: { type: 'crossfade', seconds: 3 },
        elapsed: 1, total: 3, fileTime: 2 + 0.75 * 0.963 },
    },
  })
  const screen = show(page.state).text
  for (const content of ['Maré → Lume', 'Troca suave · 3 segundos', '00:01', '00:03', 'A troca já começou.', 'Tentar de novo'])
    expect(screen).toContain(content)

  engine.emit({ ...sent, revision: 2, playback: { ...sent.playback!, mix: { ...sent.playback!.mix!, type: 'bassSwap' } } })
  expect(page.state.playback?.mix?.transition.type).toBe('bassSwap')

  // Back at the start, none has played.
  engine.emit(queued(3))
  expect(page.state).not.toHaveProperty('played')
})

it('says that the app chooses the order, without any mark on the songs, and only while the engine says so', async () => {
  // The same text the engine sends in contract/RoomContractTests.cpp.
  const text = '{"automaticOrder":true,"blocked":{},"notices":[],"queue":[{"id":"s1","name":"Maré","ready":true,"seconds":237}],"suggestionsOn":true}'
  const engine = openEngine({ revision: 1, ...JSON.parse(text) })
  const page = openPage(engine)
  await pass()
  expect(page.state).toEqual({
    automaticOrder: true, blocked: {}, notices: [], queue: [{ id: 's1', name: 'Maré', ready: true, seconds: 237 }],
    suggestionsOn: true,
  })
  const shown = show(page.state)
  expect(shown.text).toContain('Ordem automática')
  expect(shown.heard).not.toMatch(/fix[ao]|pres[ao]|solt/i)

  engine.emit(queued(2, 's1'))
  expect(page.state).not.toHaveProperty('automaticOrder')
  expect(show(page.state).text).not.toContain('Ordem automática')
})

// The same text the engine sends in contract/RoomContractTests.cpp.
const suggesting = (revision: number): RoomStatus => ({ revision, ...JSON.parse(
  '{"blocked":{},"notices":[],"queue":[{"id":"s2","name":"Brisa","ready":true,"seconds":232},{"artist":"Caio Luz","id":"s3","name":"Lume","ready":true,"seconds":252}],' +
  '"suggestion":{"id":"g1","reason":"Mesma velocidade.","song":{"artist":"Caio Luz","id":"s3","name":"Lume","seconds":252},"transition":{"beats":32,"seconds":16,"type":"bassSwap"}},"suggestionsOn":true}') })
const suggestionCard = 'Sugestão para a próxima'

it('shows the suggestion that the engine sent, with its reason, until the engine takes it away', async () => {
  const engine = openEngine(suggesting(1))
  const page = openPage(engine)
  await pass()
  const { suggestion } = page.state
  expect(suggestion).toEqual(suggesting(1).suggestion)
  const shown = show(page.state)
  for (const content of [suggestionCard, 'Lume · Caio Luz', 'Mesma velocidade.', 'Troca de graves · 16 segundos'])
    expect(shown.text).toContain(content)
  for (const name of ['Aceitar', 'Dispensar', 'Desligar sugestões']) shown.button(name)

  // The same one in another state is the same object, and nobody hears it twice.
  const before = page.state
  engine.emit({ ...suggesting(2), blocked: { redo: 'Nada para refazer.' } })
  expect(page.state).not.toBe(before)
  expect(page.state.suggestion).toBe(suggestion)
  expect(announcement(before, page.state)).not.toContain('Lume')

  engine.emit({ ...queued(3, 's2', 's3'), suggestionsOn: true })
  expect(page.state).not.toHaveProperty('suggestion')
  expect(show(page.state).text).not.toContain(suggestionCard)

  engine.emit({ ...queued(4, 's2', 's3'), suggestionsOn: false })
  expect(page.state.suggestionsOn).toBe(false)
  expect(show(page.state).click('Ativar sugestões')).toEqual([{ type: 'setSuggestions', on: true }])
})

it('answers a suggestion only once, however many times the person clicks while the engine thinks', async () => {
  const engine = openEngine(suggesting(1))
  const page = openPage(engine)
  await pass()
  engine.asked.length = 0
  const late = deferred()
  engine.answer = request => request.op === 'room' ? late.promise : undefined
  for (const name of ['Aceitar', 'Aceitar', 'Dispensar']) show(page.state).click(name).forEach(page.act)
  await pass()
  // A second request would be refused, and a warning would say that the accepted suggestion no longer holds.
  expect(engine.asked).toEqual([{ op: 'room', action: { kind: 'acceptSuggestion', suggestionId: 'g1' } }])
  late.resolve({ ...ok, room: { ...queued(2, 's3', 's2'), suggestionsOn: true } })
  await pass()
  expect(page.state.queue.map(({ id }) => id)).toEqual(['s3', 's2'])
  expect(page.state).not.toHaveProperty('suggestion')
  expect(page.state.notices).toEqual([])
})

it('says that the suggestion no longer holds, and the rest of the screen stays as it was', async () => {
  const engine = openEngine(suggesting(1))
  const page = openPage(engine)
  await pass()
  const before = page.state
  engine.answer = request => request.op === 'room' ?
    Promise.resolve(failed('InvalidTarget', 'Esta sugestão não vale mais.')) : undefined
  show(before).click('Aceitar').forEach(page.act)
  await pass()
  expect(page.state.notices).toMatchObject([{ tone: 'warning', text: 'Esta sugestão não vale mais.', actions: ['dismiss'] }])
  expect(page.state.queue).toBe(before.queue)
  expect(announcement(before, page.state)).toContain('Esta sugestão não vale mais.')

  // The refusal ends the wait, so the person can still answer while the card is there.
  engine.answer = () => undefined
  engine.asked.length = 0
  engine.room = { ...queued(2, 's2', 's3'), suggestionsOn: true }
  page.act({ type: 'dismissSuggestion', suggestionId: 'g1' })
  await pass()
  expect(engine.asked).toEqual([{ op: 'room', action: { kind: 'dismissSuggestion', suggestionId: 'g1' } }])
  expect(page.state).not.toHaveProperty('suggestion')
  expect(page.state.notices).toEqual([])
})

// The same text the engine sends in contract/RoomContractTests.cpp.
const editing = (revision: number): RoomStatus => ({ revision, ...JSON.parse(
  '{"automaticOrder":true,"blocked":{},"editor":{"choices":{"bassSwap":{"blocked":"As velocidades são distantes, e as batidas brigariam.","durations":[]},' +
  '"crossfade":{"blocked":"As velocidades são distantes, e as batidas brigariam.","durations":[]},"cut":{"durations":[]},' +
  '"fade":{"durations":[{"beats":2,"seconds":2},{"beats":4,"seconds":3}],"reason":"Já não dá tempo para uma troca mais longa.","usual":4}},' +
  '"from":"Maré","id":"e1","orderWaits":true,"songId":"s2","transition":{"beats":4,"seconds":3,"type":"fade"}},"notices":[],' +
  '"queue":[{"id":"s2","name":"Brisa","ready":true,"seconds":232,"transition":{"beats":4,"seconds":3,"type":"fade"}}],"suggestionsOn":true}') })

it('shows the editor that the engine opened, with all that it offers, until the engine closes it', async () => {
  const engine = openEngine(editing(1))
  const page = openPage(engine)
  await pass()
  // The names of the pictures are only heard, and the tip of a type says why it cannot be chosen.
  const { heard, html } = show(page.state)
  for (const content of ['Transição · subida · 3 s', 'Transição · Maré → Brisa', '>2 s<', '>3 s<',
    'Já não dá tempo para uma troca mais longa.', 'Troca suave, Troca de graves: As velocidades são distantes, e as batidas brigariam.'])
    expect(heard + html).toContain(content)
  // Another state with the same editor does not draw it again.
  const { editor } = page.state
  engine.emit({ ...editing(2), blocked: { redo: 'Nada para refazer.' } })
  expect(page.state.editor).toBe(editor)
  engine.emit(queued(3, 's2'))
  expect(page.state).not.toHaveProperty('editor')
})

it('asks the engine for what the person does in the editor, and says why it was refused', async () => {
  const engine = openEngine(editing(1))
  const page = openPage(engine)
  await pass()
  // The requests are the ones of contract/RoomContractTests.cpp.
  for (const [action, wanted] of [
    [{ type: 'editTransition', songId: 's2' }, { kind: 'editTransition', songId: 's2' }],
    [{ type: 'cancelTransition' }, { kind: 'cancelTransition' }],
    [{ type: 'applyTransition', songId: 's2', transition: { type: 'fade', beats: 2 } },
      { kind: 'applyTransition', editorId: 'e1', transition: { type: 'fade', beats: 2 } }],
    [{ type: 'setOrderWaits', on: false }, { kind: 'setOrderWaits', on: false }],
  ] as [RoomAction, object][]) {
    engine.asked.length = 0
    page.act(action)
    await pass()
    expect(engine.asked).toEqual([{ op: 'room', action: wanted }])
  }
  const reason = 'A fila mudou enquanto você escolhia. Abra a transição de novo.'
  engine.answer = request => request.op === 'room' ? Promise.resolve(failed('InvalidTarget', reason)) : undefined
  page.act({ type: 'applyTransition', songId: 's2', transition: { type: 'fade', beats: 2 } })
  await pass()
  expect(page.state.notices).toMatchObject([{ tone: 'warning', text: reason, actions: ['dismiss'] }])
})

it('applies only to the editor of that song, and only once however many times the person clicks', async () => {
  const engine = openEngine(editing(1))
  const page = openPage(engine)
  await pass()
  engine.asked.length = 0
  const apply = (songId: string): RoomAction => ({ type: 'applyTransition', songId, transition: { type: 'fade', beats: 2 } })
  page.act(apply('s9'))
  await pass()
  expect(engine.asked).toEqual([])
  expect(page.state.notices).toMatchObject([{ text: 'A fila mudou enquanto você escolhia. Abra a transição de novo.' }])
  const late = deferred()
  engine.answer = request => request.op === 'room' ? late.promise : undefined
  page.act(apply('s2'))
  page.act(apply('s2'))
  await pass()
  expect(engine.asked).toHaveLength(1)
  late.resolve({ ...ok, room: queued(2, 's2') })
  await pass()
  expect(page.state).not.toHaveProperty('editor')
  expect(page.state.notices).toEqual([])
})

// The same text the engine sends in contract/RoomContractTests.cpp.
const editingWithSuggestion = (revision: number): RoomStatus => ({ revision, ...JSON.parse(
  '{"automaticOrder":true,"blocked":{},"editor":{"choices":{"bassSwap":{"blocked":"As velocidades são distantes, e as batidas brigariam.","durations":[]},' +
  '"crossfade":{"blocked":"As velocidades são distantes, e as batidas brigariam.","durations":[]},"cut":{"durations":[]},' +
  '"fade":{"durations":[{"beats":2,"seconds":2},{"beats":4,"seconds":3}],"reason":"Já não dá tempo para uma troca mais longa.","usual":4}},' +
  '"from":"Maré","id":"e1","orderWaits":true,"songId":"s2",' +
  '"suggestion":{"id":"ts1","reason":"As velocidades são distantes. A atual some enquanto a próxima vem subindo.","transition":{"beats":4,"seconds":3,"type":"fade"}},' +
  '"transition":{"beats":0,"seconds":0,"type":"cut"}},"notices":[],' +
  '"queue":[{"id":"s2","name":"Brisa","ready":true,"seconds":232,"transition":{"beats":0,"seconds":0,"type":"cut"}}],"suggestionsOn":true}') })

it('shows the suggestion inside the editor and sends accept or dismiss with its id once', async () => {
  const engine = openEngine(editingWithSuggestion(1))
  const page = openPage(engine)
  await pass()
  const { suggestion } = page.state.editor!
  expect(suggestion).toEqual({
    id: 'ts1',
    reason: 'As velocidades são distantes. A atual some enquanto a próxima vem subindo.',
    transition: { beats: 4, seconds: 3, type: 'fade' },
  })
  const shown = show(page.state)
  for (const content of ['Subida · 3 s', 'As velocidades são distantes. A atual some enquanto a próxima vem subindo.', 'Aceitar · Tab', 'Dispensar · Esc'])
    expect(shown.heard).toContain(content)

  // Keeping the same suggestion in another revision reuses the same object.
  engine.emit({ ...editingWithSuggestion(2), blocked: { redo: 'Nada para refazer.' } })
  expect(page.state.editor?.suggestion).toBe(suggestion)

  // Clicking Aceitar twice while the engine thinks only sends acceptSuggestion once.
  engine.asked.length = 0
  const late = deferred()
  engine.answer = request => request.op === 'room' ? late.promise : undefined
  for (const name of ['Aceitar · Tab', 'Aceitar · Tab', 'Dispensar · Esc']) show(page.state).click(name).forEach(page.act)
  await pass()
  expect(engine.asked).toEqual([{ op: 'room', action: { kind: 'acceptSuggestion', suggestionId: 'ts1' } }])
  late.resolve(failed('InvalidTarget', 'Esta sugestão não vale mais.'))
  await pass()
  expect(page.state.notices).toMatchObject([{ tone: 'warning', text: 'Esta sugestão não vale mais.', actions: ['dismiss'] }])
  expect(page.state.editor).toBeDefined()

  // After a refusal, dismissing still goes through with the same suggestion id.
  engine.answer = () => undefined
  engine.asked.length = 0
  engine.room = editing(3)
  show(page.state).click('Dispensar · Esc').forEach(page.act)
  await pass()
  expect(engine.asked).toEqual([{ op: 'room', action: { kind: 'dismissSuggestion', suggestionId: 'ts1' } }])
  expect(page.state.editor?.suggestion).toBeUndefined()
})

it('never goes back to an older state, whichever way it comes', async () => {
  const engine = openEngine(queued(1))
  const late = deferred()
  engine.answer = request => request.op === 'readRoom' ? late.promise : undefined
  const page = openPage(engine)
  const shown = () => page.state.queue.map(({ id }) => id)
  engine.emit(queued(5, 'five'))
  expect(shown()).toEqual(['five'])
  late.resolve({ ...ok, room: queued(3, 'three') })
  await pass()
  engine.emit(queued(4, 'four'))
  expect(shown()).toEqual(['five'])

  // The answer to an action does not wait for the event.
  engine.answer = request => request.op === 'room' ? Promise.resolve({ ...ok, room: queued(7, 'seven') }) : undefined
  page.act({ type: 'next', change: 'cut' })
  await pass()
  expect(shown()).toEqual(['seven'])
  engine.emit(queued(6, 'six'))
  expect(shown()).toEqual(['seven'])
})

it('keeps every object that did not change, so the queue is not drawn again', async () => {
  const engine = openEngine(playing(1))
  engine.sample = 10 * rate
  const page = openPage(engine)
  await pass()
  const before = page.state
  engine.sample = 11 * rate
  await pass(200)
  const ticked = page.state
  expect(ticked.playback!.position).toBe(1)
  expect(ticked.playback!.song).toBe(before.playback!.song)
  for (const part of ['queue', 'notices', 'blocked'] as const) expect(ticked[part]).toBe(before[part])

  const [a, b, c] = before.queue
  engine.emit({ ...playing(2), queue: [song('c'), { ...song('a'), ready: false }, song('b')] })
  const { queue, notices } = page.state
  expect(queue).toEqual([c, { ...a, ready: false }, b])
  expect(queue[0]).toBe(c)
  expect(queue[2]).toBe(b)
  expect(notices).toBe(before.notices)
})

it('fills the ring of the song being read without touching the rest', async () => {
  const waiting = (id: string) => ({ id, name: id, ready: false })
  const engine = openEngine({ ...playing(4), queue: [song('a'), { ...waiting('b'), reading: {} }, waiting('c')] })
  const page = openPage(engine)
  await pass()
  const before = page.state
  expect(before.queue[1].reading).toEqual({})
  // The same text the engine sends in contract/RoomContractTests.cpp, for another state and song.
  const tell = (reading: Partial<RoomReading>) =>
    engine.tell(JSON.stringify({ progress: 0.43, revision: 4, songId: 'b', ...reading }))
  tell({})
  const told = page.state
  expect(told).toEqual({ ...before, queue: [before.queue[0], { ...waiting('b'), reading: { progress: 0.43 } }, before.queue[2]] })
  for (const place of [0, 2]) expect(told.queue[place]).toBe(before.queue[place])
  for (const part of ['playback', 'notices', 'blocked'] as const) expect(told[part]).toBe(before[part])
  expect(show(told).html).toContain('Preparando, 43%')

  // It is of another state, or of a song that is not being read here.
  for (const other of [{ revision: 3 }, { revision: 5 }, { songId: 'c' }, { songId: 'gone' }]) tell({ progress: 0.9, ...other })
  for (const broken of ['', 'null', '{']) engine.tell(broken)
  expect(page.state).toBe(told)

  // The next state takes over, and nothing comes after the screen closes.
  engine.emit({ ...playing(5), queue: [song('a'), song('b'), { ...waiting('c'), reading: { progress: 0.05 } }] })
  expect(page.state.queue.map(({ reading }) => reading)).toEqual([undefined, undefined, { progress: 0.05 }])
  page.close()
  expect(engine.listeners.size).toBe(0)
})

it('catches up with a reading that went on while the page was hidden', async () => {
  const read = (progress: number): RoomStatus =>
    ({ ...queued(4), queue: [{ id: 'a', name: 'a', ready: false, reading: { progress } }] })
  const engine = openEngine(read(0.25))
  const page = openPage(engine)
  await pass()
  // The events were lost, and the state has the same number, because only the reading went on.
  look('hidden')
  engine.room = read(0.6)
  look('visible')
  await pass()
  expect(page.state.queue[0].reading).toEqual({ progress: 0.6 })

  // An answer that left before the last event does not take the ring back.
  look('hidden')
  look('visible')
  engine.tell('{"progress":0.7,"revision":4,"songId":"a"}')
  await pass()
  expect(page.state.queue[0].reading).toEqual({ progress: 0.7 })
})

it('follows the position only while the music plays on a visible page, and never guesses it', async () => {
  const engine = openEngine(playing(1, 'stopped'))
  const page = openPage(engine)
  const reads = async (ms: number) => {
    const before = engine.count('readTransport')
    await pass(ms)
    return engine.count('readTransport') - before
  }
  await pass()
  expect(await reads(1000)).toBe(0)
  expect(page.state.playback!.position).toBe(0)

  engine.sample = 12 * rate
  engine.emit(playing(2))
  const reading = await reads(1000)
  expect(reading).toBeGreaterThan(9)
  expect(reading).toBeLessThan(31)
  expect(page.state.playback!.position).toBe(2)
  // The engine may wait for a file while it says that it plays.
  await pass(1000)
  expect(page.state.playback!.position).toBe(2)

  look('hidden')
  await pass()
  engine.emit(playing(3))
  expect(await reads(1000)).toBe(0)
  look('visible')
  expect(await reads(1000)).toBeGreaterThan(9)

  // Where it paused is only known after it did.
  engine.sample = 15 * rate
  engine.emit(playing(4, 'paused'))
  await pass(100)
  expect(page.state.playback!.position).toBe(5)
  expect(await reads(1000)).toBe(0)
})

it('does not show the old position in the song that starts over, nor stops when the screen opens again', async () => {
  const engine = openEngine(playing(1))
  engine.sample = 110 * rate
  const room = createRoom(engine.transport)
  const close = room.subscribe(() => {})
  await pass()
  expect(room.state()!.playback!.position).toBe(100)
  const slow = deferred()
  engine.answer = request => request.op === 'readTransport' ? slow.promise : undefined
  engine.emit({ ...playing(2), playback: {
    state: 'playing', song: { id: 'first', name: 'Lume', seconds: 100 }, startSample: 0, endSample: 100 * rate, changeSample: 97 * rate, sound } })
  expect(room.state()!.playback!.position).toBe(0)

  engine.answer = () => undefined
  engine.sample = rate
  slow.resolve(failed('InternalError', 'Late'))
  close()
  room.subscribe(() => {})
  await pass(100)
  expect(room.state()!.playback!.position).toBe(1)
})

it('waits for each reading of the position, and goes on when one fails', async () => {
  const engine = openEngine(playing(1))
  engine.sample = 11 * rate
  const page = openPage(engine)
  await pass()
  const slow = deferred()
  engine.answer = request => request.op === 'readTransport' ? slow.promise : undefined
  await pass(100)
  engine.asked.length = 0
  engine.emit(playing(2))
  await pass(1000)
  expect(engine.count('readTransport')).toBe(0)

  engine.answer = request => request.op === 'readTransport' ? Promise.reject(new Error('Lost')) : undefined
  slow.resolve(failed('AudioEngineUnavailable', 'Playback is not available here'))
  await pass(1000)
  expect(engine.count('readTransport')).toBeGreaterThan(9)
  expect(page.state).toMatchObject({ playback: { position: 1 }, notices: [{ id: 'n' }] })
  engine.answer = () => undefined
  engine.sample = 12 * rate
  await pass(100)
  expect(page.state.playback!.position).toBe(2)

  // It paused during a reading, which may still tell the position from before.
  const old = deferred()
  engine.answer = request => request.op === 'readTransport' ? old.promise : undefined
  await pass(100)
  engine.emit(playing(3, 'paused'))
  await pass(100)
  engine.answer = () => undefined
  engine.sample = 13 * rate
  old.resolve({ ...ok, transport: { state: 'playing', sample: 12 * rate, sampleRate: rate, output: 'ready' } })
  await pass(100)
  expect(page.state.playback!.position).toBe(3)
})

it('asks the engine for what the screen asks', async () => {
  const engine = openEngine(queued(1, 'a', 'b'))
  const page = openPage(engine)
  await pass()
  const cases: [RoomAction, Request][] = [
    ...(['play', 'pause', 'addSongs', 'addFolder', 'addDragged'] as const)
      .map((type): [RoomAction, Request] => [{ type }, { op: 'room', action: { kind: type } }]),
    ...(['cut', 'transition'] as const).flatMap((change): [RoomAction, Request][] => [
      [{ type: 'next', change }, { op: 'room', action: { kind: 'next', change } }],
      [{ type: 'playSong', songId: 'b', change }, { op: 'room', action: { kind: 'playSong', songId: 'b', change } }],
    ]),
    [{ type: 'moveSong', songId: 'a', afterId: 'b' }, { op: 'room', action: { kind: 'moveSong', songId: 'a', afterId: 'b' } }],
    [{ type: 'moveSong', songId: 'b' }, { op: 'room', action: { kind: 'moveSong', songId: 'b' } }],
    [{ type: 'requeueSong', songId: 'a', afterId: 'b' }, { op: 'room', action: { kind: 'requeueSong', songId: 'a', afterId: 'b' } }],
    [{ type: 'requeueSong', songId: 'a' }, { op: 'room', action: { kind: 'requeueSong', songId: 'a' } }],
    [{ type: 'removeSong', songId: 'a' }, { op: 'room', action: { kind: 'removeSong', songId: 'a' } }],
    [{ type: 'retryNotice', noticeId: 'n' }, { op: 'room', action: { kind: 'retryNotice', noticeId: 'n' } }],
    [{ type: 'dismissNotice', noticeId: 'n' }, { op: 'room', action: { kind: 'dismissNotice', noticeId: 'n' } }],
    [{ type: 'acceptSuggestion', suggestionId: 'g' }, { op: 'room', action: { kind: 'acceptSuggestion', suggestionId: 'g' } }],
    ...(['chooseMashup', 'cancelMashup'] as const)
      .map((type): [RoomAction, Request] => [{ type }, { op: 'room', action: { kind: type } }]),
    [{ type: 'makeMashup', voiceId: 'a', baseId: 'b' }, { op: 'room', action: { kind: 'makeMashup', voiceId: 'a', baseId: 'b' } }],
    [{ type: 'dismissSuggestion', suggestionId: 'g' }, { op: 'room', action: { kind: 'dismissSuggestion', suggestionId: 'g' } }],
    ...([false, true]).map((on): [RoomAction, Request] =>
      [{ type: 'setSuggestions', on }, { op: 'room', action: { kind: 'setSuggestions', on } }]),
    [{ type: 'newProject' }, { op: 'newProject' }],
    [{ type: 'openProject' }, { op: 'openProject' }],
    [{ type: 'saveProject' }, { op: 'saveProject' }],
    [{ type: 'saveProjectAs' }, { op: 'saveProjectAs' }],
    [{ type: 'answerSaveQuestion', answer: 'discard' }, { op: 'answerSaveQuestion', answer: 'discard' }],
    [{ type: 'undo' }, { op: 'undo' }],
    [{ type: 'redo' }, { op: 'redo' }],
  ]
  for (const [action, request] of cases) {
    engine.asked.length = 0
    page.act(action)
    await pass()
    expect(engine.asked).toEqual([request])
  }
})

it('tells how much of the song is heard, which silence at the end of a file and Próxima make shorter', async () => {
  const engine = openEngine(playing(1))
  engine.sample = 12 * rate
  const page = openPage(engine)
  await pass()
  expect(page.state.playback!.length).toBe(100)
  const sooner = playing(2)
  sooner.playback!.endSample = 16 * rate
  sooner.playback!.changeSample = 13 * rate
  engine.emit(sooner)
  expect(page.state.playback).toMatchObject({ position: 2, length: 6, change: 3, song: { seconds: 100 } })
  for (const time of ['00:02', '00:06']) expect(show(page.state).text).toContain(time)
})

it('jumps inside the song that plays, and only in it', async () => {
  const engine = openEngine(playing(1, 'paused'))
  engine.sample = 12 * rate
  const page = openPage(engine)
  await pass()
  engine.answer = request => {
    if (request.op !== 'seek') return
    engine.sample = request.sample
    return Promise.resolve({ ...ok, transport: { state: engine.room.playback!.state, sample: request.sample, sampleRate: rate, output: 'ready' } })
  }
  const jump = async (seconds: number, songId = 's') => {
    engine.asked.length = 0
    page.act({ type: 'seek', songId, seconds })
    await pass()
    return engine.asked.filter(({ op }) => op === 'seek')
  }
  // The song starts at 10 s of the mix. While paused, nothing else reads the position.
  expect(await jump(42.5)).toEqual([{ op: 'seek', sample: 52.5 * rate }])
  expect(page.state.playback!.position).toBe(42.5)
  // The engine only takes whole samples.
  expect(await jump(1 / 7)).toEqual([{ op: 'seek', sample: 10 * rate + 6857 }])

  // Before the first Play, it is where the music will start.
  engine.emit(playing(2, 'stopped'))
  expect(page.state.playback!.position).toBe(0)
  expect(await jump(30)).toHaveLength(1)
  expect(page.state.playback!.position).toBe(30)

  // Another song, or a change of songs, started since the person pressed the bar.
  expect(await jump(5, 'a')).toEqual([])
  const { playback, ...rest } = playing(3)
  engine.emit({ ...rest, playback: { ...playback!,
    mix: { to: { id: 'a', name: 'a' }, type: 'crossfade', startSample: 107 * rate, endSample: 110 * rate, sound } } })
  expect(await jump(5)).toEqual([])

  engine.emit(playing(4))
  engine.answer = request => request.op === 'seek' ?
    Promise.resolve(failed('AudioEngineUnavailable', 'Playback is not available here')) : undefined
  await jump(5)
  expect(page.state.notices.map(({ text }) => text)).toContain('O motor de som não abriu. Reinicie o deejAi e tente de novo.')
})

it('goes back to a song also in a pause and while the songs change, and the bar follows', async () => {
  const { playback, ...rest } = playing(1, 'paused')
  // The song that leaves started at 10 s of the mix, and the change at 107 s.
  const engine = openEngine({ ...rest, playback: { ...playback!,
    mix: { to: { id: 'a', name: 'a' }, type: 'crossfade', startSample: 107 * rate, endSample: 110 * rate, sound } } })
  engine.sample = 108 * rate
  const page = openPage(engine)
  await pass()
  expect(page.state.playback!.position).toBe(98)
  engine.answer = request => {
    if (request.op !== 'room') return
    engine.sample = 10 * rate
    engine.room = playing(2, 'paused')
    return undefined
  }
  engine.asked.length = 0
  page.act({ type: 'previous' })
  await pass()
  expect(engine.asked[0]).toEqual({ op: 'room', action: { kind: 'previous' } })
  expect(page.state.playback!.mix).toBeUndefined()
  expect(page.state.playback!.position).toBe(0)

  // At another point of the same song only the position changes, and the Sala has no new state to tell.
  engine.sample = 15 * rate
  engine.emit(playing(3, 'paused'))
  await pass()
  expect(page.state.playback!.position).toBe(5)
  engine.answer = request => {
    if (request.op === 'room') engine.sample = 10 * rate
    return undefined
  }
  page.act({ type: 'previous' })
  await pass()
  expect(page.state.playback!.position).toBe(0)
})

it('shows the chosen point at once, and goes back when the engine refuses the jump', async () => {
  const engine = openEngine(playing(1))
  engine.sample = 12 * rate
  const page = openPage(engine)
  await pass()
  const old = deferred(), jump = deferred()
  engine.answer = request => request.op === 'readTransport' ? old.promise : request.op === 'seek' ? jump.promise : undefined
  await pass(100)
  page.act({ type: 'seek', songId: 's', seconds: 60 })
  expect(page.state.playback!.position).toBe(60)
  // This reading was asked before the jump.
  old.resolve({ ...ok, transport: { state: 'playing', sample: 13 * rate, sampleRate: rate, output: 'ready' } })
  engine.answer = request => request.op === 'readTransport' ? new Promise(() => {}) : undefined
  await pass()
  expect(page.state.playback!.position).toBe(60)
  engine.answer = () => undefined
  jump.resolve(failed('InternalError', 'No'))
  await pass(100)
  expect(page.state.playback!.position).toBe(2)
})

it('shows why an action was refused, until the person dismisses it or does something else', async () => {
  const engine = openEngine(playing(1, 'stopped'))
  const page = openPage(engine)
  await pass()
  const own = page.state.notices
  const refuse = async (action: RoomAction, answer: Promise<Response>) => {
    engine.answer = () => answer
    page.act(action)
    await pass()
    engine.answer = () => undefined
    return page.state.notices.filter(notice => !own.includes(notice))
  }
  const [notice, ...others] = await refuse({ type: 'next', change: 'cut' },
    Promise.resolve(failed('InvalidTarget', 'A troca para esta música já vai começar.')))
  expect(others).toEqual([])
  expect(notice).toMatchObject({ tone: 'warning', text: 'A troca para esta música já vai começar.', actions: ['dismiss'] })
  engine.asked.length = 0
  page.act({ type: 'dismissNotice', noticeId: notice.id })
  await pass()
  expect(page.state.notices).toEqual(own)
  expect(engine.asked).toEqual([])

  const texts = async (action: RoomAction, answer: Promise<Response>) => (await refuse(action, answer)).map(({ text }) => text)
  expect(await texts({ type: 'undo' }, Promise.resolve(failed('HistoryRefused', 'Pause a música para desfazer.'))))
    .toEqual(['Pause a música para desfazer.'])
  // Any other message about undo is for programmers.
  expect(await texts({ type: 'undo' }, Promise.resolve(failed('GroupAlreadyActive', 'A transaction is open'))))
    .toEqual(['Termine a edição atual primeiro.'])
  expect(await texts({ type: 'saveProject' }, Promise.resolve(failed('SaveFailed', 'Escolha outro lugar.'))))
    .toEqual(['Escolha outro lugar.'])
  expect(await texts({ type: 'saveProjectAs' }, Promise.resolve(failed('Unavailable', 'Não dá para salvar agora.'))))
    .toEqual(['Não dá para salvar agora.'])
  expect(await texts({ type: 'openProject' }, Promise.resolve(failed('OpenFailed', 'Este projeto já está aberto.'))))
    .toEqual(['Este projeto já está aberto.'])
  expect(await texts({ type: 'answerSaveQuestion', answer: 'save' }, Promise.resolve(failed('SaveFailed', 'Escolha outro lugar.'))))
    .toEqual(['Escolha outro lugar.'])
  expect(await texts({ type: 'play' }, Promise.reject(new Error('Lost'))))
    .toEqual(['Algo deu errado no deejAi. Tente de novo.'])
  // Giving up is not a refusal, and it takes the last one away.
  expect(await texts({ type: 'addFolder' }, Promise.resolve({ ...ok, cancelled: true }))).toEqual([])
})

it('shows the name of the project and what is not saved, and offers only what works', async () => {
  const engine = openEngine(queued(1, 'a'))
  const page = openPage(engine)
  await pass()
  const offered = () => show(page.state).names.filter(name => /projeto|salv/i.test(name))
  expect(offered()).toEqual([])
  const steps = [
    [{ unsaved: false, saving: false }, 'Projeto novo', 'Salvar'],
    [{ unsaved: true, saving: false }, 'Projeto novo', 'Salvar · Alterações sem salvar'],
    [{ unsaved: true, saving: true }, 'Projeto novo · Salvando…', 'Salvar · Alterações sem salvar'],
    [{ name: 'Fim de tarde', unsaved: true, saving: false }, 'Fim de tarde', 'Salvar · Alterações sem salvar'],
    [{ name: 'Fim de tarde', unsaved: false, saving: false }, 'Fim de tarde', 'Salvar'],
  ] as const
  for (const [index, [project, text, save]] of steps.entries()) {
    engine.emit({ ...queued(index + 2, 'a'), project })
    expect(page.state.project).toEqual(project)
    // The name of the project, up to the player.
    const { html } = show(page.state)
    expect(html).toContain(`>${text}<`)
    expect(html).not.toMatch(/>[^<]*Alterações sem salvar/)
    expect(offered()).toEqual(['Projeto', 'Novo projeto', 'Salvar como…', 'Abrir projeto', save])
  }
})

it('warns that the automatic copies fail, also with an empty queue, until the engine says that they work', async () => {
  const engine = openEngine(queued(1))
  const page = openPage(engine)
  await pass()
  const project = { name: 'Fim de tarde', unsaved: true, saving: false }
  const copyProblem = 'A cópia automática falhou. Use Salvar como…'
  let revision = 1
  for (const songs of [[], ['a']]) {
    engine.emit({ ...queued(++revision, ...songs), project })
    const before = page.state
    engine.emit({ ...queued(++revision, ...songs), project: { ...project, copyProblem } })
    const failing = page.state
    // Once on the screen, and as a warning.
    expect(show(failing).html.split(copyProblem)).toHaveLength(2)
    expect(show(failing).html).toMatch(new RegExp(`class="[^"]*\\bwarning\\b[^"]*"(?:(?!</div>).)*${copyProblem}`))
    // Aloud too, but not again with each change that comes while they still fail.
    expect(announcement(before, failing)).toBe(copyProblem)
    engine.emit({ ...queued(++revision, ...songs), project: { ...project, unsaved: false, copyProblem } })
    expect(announcement(failing, page.state)).toBe('')
    engine.emit({ ...queued(++revision, ...songs), project })
    expect(show(page.state).html).not.toContain(copyProblem)
  }
})

const tide = { name: 'Fim de tarde', unsaved: false, saving: false }
/** Songs whose file was not found when the project opened, in the text that the engine sends. */
const without = (revision: number, missing: readonly string[], ...songs: string[]): RoomStatus =>
  JSON.parse(JSON.stringify({ ...queued(revision, ...songs), project: { ...tide, missing } }))
const lost = {
  one: 'Não encontramos o arquivo da música “Aurora”. Ela fica em silêncio, e as outras tocam normalmente. ' +
    'Se você mudou algo na pasta do projeto, coloque de volta e abra o projeto de novo. Se não, adicione a música outra vez.',
  two: 'Não encontramos o arquivo de 2 músicas: “Aurora” e “Maré alta”. Elas ficam em silêncio, e as outras tocam normalmente. ' +
    'Se você mudou algo na pasta do projeto, coloque de volta e abra o projeto de novo. Se não, adicione as músicas outra vez.',
  four: 'Não encontramos o arquivo de 4 músicas: “Aurora”, “Maré alta”, “Cais” e “Lume”. Elas ficam em silêncio, e as outras tocam ' +
    'normalmente. Se você mudou algo na pasta do projeto, coloque de volta e abra o projeto de novo. Se não, adicione as músicas outra vez.',
}

it.each([
  ['one song', ['Aurora'], lost.one],
  ['two songs', ['Aurora', 'Maré alta'], lost.two],
  ['four songs', ['Aurora', 'Maré alta', 'Cais', 'Lume'], lost.four],
])('warns which songs have no file and what to do, with %s', async (_, missing, warning) => {
  const engine = openEngine(queued(1))
  const page = openPage(engine)
  await pass()
  let revision = 1
  // Also when nothing is left in the queue.
  for (const songs of [[], ['a']]) {
    engine.emit({ ...queued(++revision, ...songs), project: tide })
    const before = page.state
    engine.emit(without(++revision, missing, ...songs))
    const opened = page.state
    // Once on the screen, as a warning, and beside the button that takes it away.
    const { html, names } = show(opened)
    expect(html).toContain(warning)
    expect(html.split(warning)).toHaveLength(2)
    expect(html).toMatch(new RegExp(`class="[^"]*\\bwarning\\b[^"]*"(?:(?!</div>).)*${warning}(?:(?!</div>).)*Dispensar`))
    expect(names.filter(name => name === 'Dispensar')).toHaveLength(1)
    // The project opened as it was saved.
    expect(names).toContain('Salvar')
    // Aloud too, but not again with each change that comes while it is there.
    expect(announcement(before, opened)).toBe(warning)
    engine.emit(without(++revision, missing, ...songs, 'z'))
    expect(announcement(opened, page.state)).not.toContain(warning)
    // The files are back, and the project opened again.
    engine.emit({ ...queued(++revision, ...songs), project: tide })
    expect(show(page.state).html).not.toContain('Não encontramos')
  }
})

it('does not say that the others play when no song has its file', async () => {
  const engine = openEngine(queued(1))
  const page = openPage(engine)
  await pass()
  for (const [index, [missing, text]] of ([
    [['Aurora'], lost.one.replace(', e as outras tocam normalmente', '')],
    [['Aurora', 'Maré alta'], lost.two.replace(', e as outras tocam normalmente', '')],
  ] as const).entries()) {
    engine.emit({ ...queued(index + 2, 'a'), project: { ...tide, missing: [...missing], allMissing: true } })
    expect(text).toMatch(/ em silêncio\. Se você/)
    expect(show(page.state).html).toContain(text)
  }
})

it('takes the warning about songs without a file away when the engine hears that the person dismissed it', async () => {
  const engine = openEngine(without(1, ['Aurora', 'Maré alta'], 'a'))
  const page = openPage(engine)
  await pass()
  const dismiss = async (answer?: Response) => {
    const actions = show(page.state).click('Dispensar')
    expect(actions).toHaveLength(1)
    engine.asked.length = 0
    engine.answer = () => Promise.resolve(answer ?? { ...ok, room: engine.room })
    actions.forEach(page.act)
    await pass()
    engine.answer = () => undefined
    // The project keeps it, not the Sala.
    expect(engine.asked).toEqual([{ op: 'dismissMissingSongs' }])
  }
  await dismiss(failed('Unavailable', 'Agora não.'))
  // It did not go away, and the person has to know.
  expect(show(page.state).html).toContain(lost.two)
  expect(page.state.notices).toHaveLength(1)
  page.act({ type: 'dismissNotice', noticeId: page.state.notices[0].id })
  await pass()

  engine.room = { ...queued(2, 'a'), project: tide }
  await dismiss()
  expect(show(page.state).html).not.toContain('Não encontramos')
  // Another project has its own.
  engine.emit(without(3, ['Aurora'], 'a'))
  expect(show(page.state).html).toContain(lost.one)
})

it('updates and clears the missing-file notice as files disappear and return while the project is open', async () => {
  const engine = openEngine({ ...queued(1, 'a', 'b'), project: tide })
  const page = openPage(engine)
  await pass()
  expect(show(page.state).html).not.toContain('Não encontramos')

  // First song loses its file while the project is open: the #242 notice appears and is announced.
  const open = page.state
  engine.emit(without(2, ['Aurora'], 'a', 'b'))
  expect(show(page.state).html).toContain(lost.one)
  expect(announcement(open, page.state)).toBe(lost.one)

  // A second song also loses its file: notice grows to two songs and announces the change.
  const oneGone = page.state
  engine.emit(without(3, ['Aurora', 'Maré alta'], 'a', 'b'))
  expect(show(page.state).html).toContain(lost.two)
  expect(announcement(oneGone, page.state)).toBe(lost.two)

  // Aurora's file returns: only Maré alta remains in the notice.
  engine.emit(without(4, ['Maré alta'], 'a', 'b'))
  const onlyMare = lost.one.replace('Aurora', 'Maré alta')
  expect(show(page.state).html).toContain(onlyMare)
  expect(show(page.state).html).not.toContain('Aurora')

  // Dismissing sends dismissMissingSongs and clears the notice.
  engine.asked.length = 0
  engine.room = { ...queued(5, 'a', 'b'), project: tide }
  engine.answer = () => Promise.resolve({ ...ok, room: engine.room })
  show(page.state).click('Dispensar').forEach(page.act)
  await pass()
  engine.answer = () => undefined
  expect(engine.asked).toEqual([{ op: 'dismissMissingSongs' }])
  expect(show(page.state).html).not.toContain('Não encontramos')

  // After dismissal, another song loses its file: the notice reappears and is announced again.
  const dismissed = page.state
  engine.emit(without(6, ['Maré alta', 'Cais'], 'a', 'b'))
  const mareAndCais = lost.two.replace('“Aurora” e “Maré alta”', '“Maré alta” e “Cais”')
  expect(show(page.state).html).toContain(mareAndCais)
  expect(announcement(dismissed, page.state)).toBe(mareAndCais)

  // All files return: the notice disappears on its own.
  engine.emit({ ...queued(7, 'a', 'b'), project: tide })
  expect(show(page.state).html).not.toContain('Não encontramos')
})

/** The open project while another one waits for the choice of a version, in the text of contract/RoomContractTests.cpp. */
const offering = (revision: number, change: object = {}): RoomStatus => {
  const project = JSON.parse('{"name":"Fim de tarde","offer":{"copiedAt":"2026-12-26T00:40:00Z","id":"o1","kind":"version",' +
    '"name":"Praia","savedAt":"2026-12-24T22:05:00Z"},"saving":false,"unsaved":false}')
  return { ...queued(revision, 'a'), project: { ...project, offer: { ...project.offer, ...change } } }
}
/** A time on the clock of the person, as the engine writes it. */
const at = (day: number, hour: number, minute: number) => new Date(2026, 11, day, hour, minute).toISOString().replace('.000', '')
const choices = ['Abrir a cópia', 'Abrir a versão salva', 'Cancelar']

it.each([
  ['today and yesterday', at(25, 21, 40), at(24, 19, 5), 'hoje às 21:40', 'ontem às 19:05'],
  ['either side of midnight', at(25, 0, 2), at(24, 23, 58), 'hoje às 00:02', 'ontem às 23:58'],
  ['days ago', at(23, 23, 59), at(3, 8, 5), '23/12/2026 às 23:59', '03/12/2026 às 08:05'],
])('asks which version to open and says when each one is from, with times of %s', async (_, copiedAt, savedAt, copied, saved) => {
  vi.setSystemTime(new Date(2026, 11, 25, 22, 0))
  const engine = openEngine({ ...queued(1, 'a'), project: tide })
  const page = openPage(engine)
  await pass()
  expect(askVersion(page.state.project).title).toBe('')
  engine.emit(offering(2, { copiedAt, savedAt }))
  const question = askVersion(page.state.project)
  expect(question.title).toBe('Qual versão você quer abrir?')
  // A screen reader says all of it when the question opens.
  expect(question.description).toBe('“Praia” tem uma cópia automática mais nova que a versão salva. ' +
    `Cópia automática: ${copied} Versão salva: ${saved} Nenhuma das duas será apagada agora.`)
  expect(question.names).toEqual(choices)
  // The Sala behind it is still the open project.
  expect(show(page.state).html).toContain('>Fim de tarde<')
  // One question at a time, and the one about what is not saved comes first.
  expect(askVersion({ ...page.state.project!, asking: true }).title).toBe('')
})

it('tells the engine which version the person chose, and Esc is the same as Cancelar', async () => {
  const engine = openEngine(offering(1))
  const page = openPage(engine)
  await pass()
  let revision = 1
  for (const [choose, answer] of [
    [() => askVersion(page.state.project).click('Abrir a cópia'), 'copy'],
    [() => askVersion(page.state.project).click('Abrir a versão salva'), 'saved'],
    [() => askVersion(page.state.project).click('Cancelar'), 'cancel'],
    [() => askVersion(page.state.project).escape(), 'cancel'],
  ] as const) {
    const id = 'o' + ++revision
    engine.emit(offering(revision, { id }))
    const actions = choose()
    expect(actions).toHaveLength(1)
    engine.asked.length = 0
    engine.room = { ...queued(++revision, 'a'), project: tide }
    engine.answer = () => Promise.resolve({ ...ok, room: engine.room })
    actions.forEach(page.act)
    await pass()
    engine.answer = () => undefined
    expect(engine.asked).toEqual([{ op: 'answerProjectOffer', id, answer }])
    // The answer already takes the question away.
    expect(askVersion(page.state.project).title).toBe('')
    expect(page.state.notices).toEqual([])
  }
})

it('says why the choice of a version was refused, and asks again until the engine takes the question away', async () => {
  const engine = openEngine(offering(1))
  const page = openPage(engine)
  await pass()
  for (const [answer, message] of [
    [() => Promise.resolve(failed('Unavailable', 'Não dá para abrir projetos agora.')), 'Não dá para abrir projetos agora.'],
    [() => Promise.reject(new Error('Lost')), 'Algo deu errado no deejAi. Tente de novo.'],
  ] as const) {
    engine.answer = answer
    askVersion(page.state.project).click('Abrir a cópia').forEach(page.act)
    await pass()
    engine.answer = () => undefined
    expect(page.state.notices.map(({ text }) => text)).toEqual([message])
    expect(askVersion(page.state.project).names).toEqual(choices)
  }
  // Another project was opened, and later one more is asked for.
  engine.emit({ ...queued(2, 'b'), project: { ...tide, name: 'Praia' } })
  expect(askVersion(page.state.project).title).toBe('')
  engine.emit(offering(3, { id: 'o2', name: 'Serra' }))
  const next = askVersion(page.state.project)
  expect(next.description).toContain('“Serra” tem')
  expect(next.click('Abrir a versão salva')).toEqual([{ type: 'answerProjectOffer', id: 'o2', answer: 'saved' }])
})

const output = (revision: number, volumeDb: number, muted = false): RoomStatus =>
  JSON.parse(JSON.stringify({ ...playing(revision), output: { volumeDb, muted } }))

it('shows the volume that the engine keeps, and asks for another one outside the actions of the Sala', async () => {
  // The same text the engine sends in contract/RoomContractTests.cpp.
  const text = '{"blocked":{},"notices":[],"output":{"muted":false,"volumeDb":-5.81},"queue":[],"suggestionsOn":true}'
  const engine = openEngine({ revision: 1, ...JSON.parse(text) })
  const page = openPage(engine)
  await pass()
  expect(page.state).toEqual({ blocked: {}, notices: [], output: { muted: false, volumeDb: -5.81 }, queue: [], suggestionsOn: true })
  engine.asked.length = 0
  page.act({ type: 'setOutputVolume', volumeDb: -18.06, muted: true })
  await pass()
  expect(engine.asked).toEqual([{ op: 'setOutputVolume', volumeDb: -18.06, muted: true }])
  engine.emit(queued(2))
  expect(page.state).not.toHaveProperty('output')
})

it('keeps the volume under the finger while the answers are late, and goes back when the engine refuses it', async () => {
  const engine = openEngine(output(1, 0))
  const page = openPage(engine)
  await pass()
  const answers = [deferred(), deferred(), deferred()], waiting = [...answers]
  engine.answer = request => (request.op as string) === 'setOutputVolume' ? waiting.shift()!.promise : undefined
  page.act({ type: 'setOutputVolume', volumeDb: -6, muted: false })
  page.act({ type: 'setOutputVolume', volumeDb: -12, muted: false })
  expect(page.state.output).toEqual({ volumeDb: -12, muted: false })
  // About the first place, when the person is already in the second.
  answers[0].resolve({ ...ok, room: output(2, -6) })
  await pass()
  expect(page.state.output).toEqual({ volumeDb: -12, muted: false })
  answers[1].resolve({ ...ok, room: output(3, -12) })
  await pass()
  expect(page.state.output).toEqual({ volumeDb: -12, muted: false })

  const own = page.state.notices
  page.act({ type: 'setOutputVolume', volumeDb: -20, muted: false })
  answers[2].resolve(failed('Unavailable', 'Não dá para mudar o volume agora.'))
  await pass()
  expect(page.state.output).toEqual({ volumeDb: -12, muted: false })
  expect(page.state.notices.filter(notice => !own.includes(notice)).map(({ text }) => text))
    .toEqual(['Não dá para mudar o volume agora.'])
})

it('shows that files can be dropped until the engine says how every drag ended', async () => {
  const engine = openEngine(queued(1))
  const page = openPage(engine)
  await pass()
  expect(page.state.dropping).toBeFalsy()
  const drags = [deferred(), deferred()]
  engine.answer = request => request.op === 'room' ? drags[engine.count('room') - 1].promise : undefined
  // The engine decides what a second one means: the same drag again, or more songs while a folder is still being read.
  page.act({ type: 'addDragged' })
  page.act({ type: 'addDragged' })
  await pass(5000)
  engine.emit(queued(2, 'a'))
  expect(page.state).toMatchObject({ dropping: true, queue: [{ id: 'a' }] })
  expect(engine.count('room')).toBe(2)
  drags[1].resolve({ ...ok, cancelled: true })
  await pass()
  expect(page.state.dropping).toBe(true)
  drags[0].resolve({ ...ok, room: queued(3, 'a', 'b') })
  await pass()
  expect(page.state.dropping).toBeFalsy()
  expect(page.state.queue).toHaveLength(2)
  expect(page.state.notices).toEqual([])
})

it('recovers after a reload, a hidden page, a broken event and an engine without a Sala', async () => {
  const engine = openEngine(queued(4, 'a'))
  engine.answer = () => Promise.resolve(failed('Unavailable', 'A Sala não está disponível agora.'))
  const first = openPage(engine)
  await pass()
  expect(first.state).toMatchObject({ queue: [], notices: [{ text: 'A Sala não está disponível agora.' }] })
  engine.answer = () => undefined
  engine.emit(queued(5, 'a'))
  expect(first.state).toMatchObject({ queue: [{ id: 'a' }], notices: [] })
  first.close()

  const page = openPage(engine)
  await pass()
  expect(page.state.queue).toHaveLength(1)
  // What happened while nobody was looking.
  look('hidden')
  engine.room = queued(6, 'a', 'b')
  look('visible')
  await pass()
  expect(page.state.queue).toHaveLength(2)
  engine.emit({ revision: 'x' } as unknown as RoomStatus)
  engine.room = queued(7, 'a', 'b', 'c')
  await pass()
  expect(page.state.queue).toHaveLength(3)
  // A reading that failed is forgotten as soon as another works, even without news.
  engine.answer = () => Promise.reject(new Error('Lost'))
  look('visible')
  await pass()
  expect(page.state).toMatchObject({ queue: [{}, {}, {}], notices: [{ text: 'Algo deu errado no deejAi. Tente de novo.' }] })
  engine.answer = () => undefined
  look('visible')
  await pass()
  expect(page.state.notices).toEqual([])

  page.close()
  engine.asked.length = 0
  look('visible')
  engine.emit(playing(8))
  await pass(1000)
  expect(engine.asked).toEqual([])
  expect(engine.listeners.size).toBe(0)
})

it('sends editSongInfo to the engine with songId, title and artist', async () => {
  const engine = openEngine(playing(1))
  const page = openPage(engine)
  await pass()

  engine.asked.length = 0
  page.act({ type: 'editSongInfo', songId: 's', title: 'Maré (Ao Vivo)', artist: 'Nina Sul' })
  await pass()
  expect(engine.asked).toEqual([
    { op: 'room', action: { kind: 'editSongInfo', songId: 's', title: 'Maré (Ao Vivo)', artist: 'Nina Sul' } },
  ])

  engine.asked.length = 0
  page.act({ type: 'editSongInfo', songId: 's', title: '', artist: '' })
  await pass()
  expect(engine.asked).toEqual([
    { op: 'room', action: { kind: 'editSongInfo', songId: 's', title: '', artist: '' } },
  ])

  page.close()
})
