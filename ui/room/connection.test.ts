// Acceptance tests for the piece between the engine and the Sala screen, with a false engine.
import { afterEach, beforeEach, expect, it, vi } from 'vitest'
import type { Transport } from '../commands'
import type { CommandError, Request, Response, RoomReading, RoomSound, RoomStatus } from '../contract.generated'
import { createRoom } from './connection'
import type { RoomAction, RoomState } from './state'
import { show } from './testing'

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
    close, act: room.act, levels: room.levels,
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
const playing = (revision: number, state: 'stopped' | 'playing' | 'paused' = 'playing'): RoomStatus => ({
  ...queued(revision, 'a', 'b', 'c'), blocked: { undo: 'Este trecho já tocou.' },
  playback: { state, song: { id: 's', name: 'Maré', seconds: 100 }, startSample: 10 * rate, endSample: 110 * rate, changeSample: 107 * rate },
  notices: [{ id: 'n', tone: 'info', text: 'Esperando a música.', actions: ['dismiss'] }],
})

it('shows what the engine sent, with the position in seconds', async () => {
  // The same text the engine sends in contract/RoomContractTests.cpp.
  const text = '{"blocked":{"next":"A troca já começou."},"notices":[{"actions":["retry","dismiss"],"id":"n1","text":"Farol.wav não abriu.","tone":"error"},{"actions":["dismiss"],"id":"n2","text":"3 músicas não couberam na fila.","tone":"warning"}],' +
    '"playback":{"changeSample":20688000,"endSample":20832000,"mix":{"endSample":20832000,' +
    '"sound":{"bass":{"belowHz":180,"points":[[20750000,-48],[20774000,0]]},"mediaId":"m2","sourceOffsetSamples":96000,"speed":0.963,"startSample":20700000,"volume":[[20700000,-120],[20832000,-6.25]]},' +
    '"startSample":20688000,"to":{"id":"s2","name":"Lume"},"type":"crossfade"},"song":{"artist":"Nina Sul","bpm":120.5,"id":"s1","name":"Maré","seconds":237},' +
    '"sound":{"mediaId":"m1","sourceOffsetSamples":48000,"speed":1,"startSample":9456000,"volume":[[20688000,-3.5],[20832000,-120]]},"startSample":9456000,"state":"playing"},' +
    '"played":[{"id":"s0","name":"Cais","seconds":200}],' +
    '"queue":[{"blocked":"A troca para esta música já vai começar.","id":"s3","name":"Brisa","ready":true,"seconds":232},{"id":"s4","name":"pulso.mp3","reading":{"progress":0.42},"ready":false},{"id":"s5","name":"farol.wav","ready":false}]}'
  const sent: RoomStatus = { revision: 1, ...JSON.parse(text) }
  const engine = openEngine(sent)
  engine.sample = 20736000
  const page = openPage(engine)
  await pass()
  const { blocked, played, queue, notices } = sent
  expect(played).toHaveLength(1)
  expect(page.state).toEqual({
    blocked, played, queue, notices,
    playback: {
      state: 'playing', song: sent.playback!.song, position: 235, length: 237, change: 234,
      mix: { to: { id: 's2', name: 'Lume' }, transition: { type: 'crossfade', seconds: 3 }, elapsed: 1, total: 3 },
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
  page.act({ type: 'next' })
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
    state: 'playing', song: { id: 'first', name: 'Lume', seconds: 100 }, startSample: 0, endSample: 100 * rate, changeSample: 97 * rate } })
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
    ...(['play', 'pause', 'next', 'addSongs', 'addFolder', 'addDragged'] as const)
      .map((type): [RoomAction, Request] => [{ type }, { op: 'room', action: { kind: type } }]),
    [{ type: 'moveSong', songId: 'a', afterId: 'b' }, { op: 'room', action: { kind: 'moveSong', songId: 'a', afterId: 'b' } }],
    [{ type: 'moveSong', songId: 'b' }, { op: 'room', action: { kind: 'moveSong', songId: 'b' } }],
    [{ type: 'removeSong', songId: 'a' }, { op: 'room', action: { kind: 'removeSong', songId: 'a' } }],
    [{ type: 'retryNotice', noticeId: 'n' }, { op: 'room', action: { kind: 'retryNotice', noticeId: 'n' } }],
    [{ type: 'dismissNotice', noticeId: 'n' }, { op: 'room', action: { kind: 'dismissNotice', noticeId: 'n' } }],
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
    mix: { to: { id: 'a', name: 'a' }, type: 'crossfade', startSample: 107 * rate, endSample: 110 * rate } } })
  expect(await jump(5)).toEqual([])

  engine.emit(playing(4))
  engine.answer = request => request.op === 'seek' ?
    Promise.resolve(failed('AudioEngineUnavailable', 'Playback is not available here')) : undefined
  await jump(5)
  expect(page.state.notices.map(({ text }) => text)).toContain('O motor de som não abriu. Reinicie o deejAi e tente de novo.')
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
  const [notice, ...others] = await refuse({ type: 'next' },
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
    expect(offered()).toEqual(['Projeto', 'Salvar como…', save])
  }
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

// The bars that move with the sound. The false engine measures five of them, 30 times a second.
const edgesHz = [40, 90, 160, 200, 1000, 8000], unitDb = 0.3, steps = 30, turn = 200
/** The lowest bar rises at each step and starts again after 200, so it tells the place. The others are above it. */
const byte = (step: number, bar: number) => 40 + step % turn + 3 * bar
const flat = (db: number): RoomSound['volume'] => [[0, db]]
const at = (seconds: number) => Math.round(seconds * rate)

/** An engine that plays by itself, and measures the songs when `spectrum` is ready. */
function playEngine(playback: Partial<NonNullable<RoomStatus['playback']>>, from: number) {
  const engine = openEngine({ ...playing(1), playback: { ...playing(1).playback!, ...playback } })
  const started = performance.now()
  const sample = () => Math.round((from + (performance.now() - started) / 1000) * rate)
  const heard = { spectrum: 'ready' as 'ready' | 'pending' | 'none', transport: 'playing' as 'playing' | 'paused', ranges: [] as string[] }
  engine.answer = async request => {
    if (request.op === 'readTransport')
      return { ...ok, transport: { state: heard.transport, sample: sample(), sampleRate: rate, output: 'ready' } }
    if (request.op !== 'readSpectrum') return undefined as unknown as Response
    const { mediaId, range } = request
    heard.ranges.push(`${mediaId} ${range.startSample / rate}`)
    if (heard.spectrum !== 'ready') return { ...ok, spectrum: { mediaId, state: heard.spectrum } }
    const firstStep = Math.ceil(range.startSample / rate * steps), count = Math.ceil(range.endSample / rate * steps) - firstStep
    const levels = Array.from({ length: count * 5 }, (_, i) => String.fromCharCode(byte(firstStep + Math.floor(i / 5), i % 5)))
    return { ...ok, spectrum: { mediaId, state: 'ready', stepsPerSecond: steps, firstStep, edgesHz, unitDb, levels: btoa(levels.join('')) } }
  }
  return { engine, heard, seconds: () => sample() / rate }
}
/** The place in the file that the levels come from, in seconds. It starts again every 200 steps. */
const placeOf = (levels: Float32Array | undefined) => levels && (levels[0] / unitDb - 40) / steps
const near = (levels: Float32Array | undefined, seconds: number, when: string) => {
  expect(placeOf(levels), when).toBeDefined()
  expect(Math.abs(placeOf(levels)! - seconds % (turn / steps)), `${when}: ${placeOf(levels)} of ${seconds % (turn / steps)}`).toBeLessThan(0.004)
}

it('gives the bars the point of the file that is heard, between two readings, after a jump and at another speed', async () => {
  // Enters 40 s into its file, 4% slower.
  const sound = { mediaId: 'm', startSample: at(10), sourceOffsetSamples: at(40), speed: 0.96, volume: flat(0) }
  const { engine, seconds } = playEngine({ sound }, 30)
  const file = () => 40 + (seconds() - 10) * 0.96
  const page = openPage(engine)
  await pass(5)
  page.levels('s')
  await pass(1)
  for (let frame = 0; frame < 25; ++frame) {
    near(page.levels('s'), file(), `frame ${frame}`)
    await pass(16)
  }
  expect(page.levels('another'), 'a song that is not heard').toBeUndefined()

  // The bars do not wait for the engine to answer, and never show the old place.
  const answer = deferred(), usual = engine.answer
  engine.answer = request => request.op === 'seek' ? answer.promise : usual(request)
  page.act({ type: 'seek', songId: 's', seconds: 60.5 })
  page.levels('s')
  await pass(1)
  near(page.levels('s'), 40 + 60.5 * 0.96, 'after the jump')
  answer.resolve({ ...ok, transport: { state: 'playing', sample: at(70.5), sampleRate: rate, output: 'ready' } })
})

it('gives each song of a change what is heard of it, with the volume and the bass that the engine tells', async () => {
  const leaves = { mediaId: 'm', startSample: 0, sourceOffsetSamples: 0, speed: 1,
    volume: [[at(100), -2], [at(104), -8], [at(106), -120]] as RoomSound['volume'],
    bass: { belowHz: 180, points: [[at(101), 0], [at(102), -48]] as RoomSound['volume'] } }
  // It only starts 2 s after the change does.
  const comes = { mediaId: 'n', startSample: at(102), sourceOffsetSamples: at(1), speed: 1,
    volume: [[at(102), -120], [at(102.5), -20], [at(105), -4]] as RoomSound['volume'] }
  const { engine, seconds } = playEngine({ startSample: 0, changeSample: at(100), endSample: at(106), sound: leaves,
    mix: { to: { id: 'a', name: 'a' }, type: 'fade', startSample: at(100), endSample: at(106), sound: comes } }, 99.9)
  const page = openPage(engine)
  await pass(5)
  for (const id of ['s', 'a']) page.levels(id)
  await pass(1)

  const valueAt = (points: RoomSound['volume'], second: number) => {
    const next = points.findIndex(([sample]) => sample > second * rate)
    if (next <= 0) return points.at(next)![1]
    const [[from, low], [to, high]] = points.slice(next - 1, next + 1)
    return low + (high - low) * (second * rate - from) / (to - from)
  }
  /** What the EQ does to the middle of a bar, as audio/README.md tells. */
  const eq = (db: number, bar: number) => {
    const slope = (Math.sqrt(edgesHz[bar] * edgesHz[bar + 1]) / 180) ** 16
    return 10 * Math.log10((10 ** (db / 10) + slope) / (1 + slope))
  }
  for (const [id, sound] of [['s', leaves], ['a', comes]] as const) expect(sound.volume.length, id).toBeGreaterThan(1)
  for (let i = 0; i < 28; ++i) {
    const now = seconds()
    for (const [id, sound] of [['s', leaves], ['a', comes]] as const) {
      const levels = page.levels(id), started = now * rate >= sound.startSample
      const step = ((now * rate - sound.startSample + sound.sourceOffsetSamples) / rate) * steps
      // Between two steps the level is between theirs, and here the lowest one starts again.
      if (started && step % turn > turn - 1) continue
      for (let bar = 0; bar < 5; ++bar) {
        const held = 'bass' in sound ? eq(valueAt(sound.bass.points, now), bar) : 0
        const wanted = started ? Math.max(0, unitDb * (40 + step % turn + 3 * bar) + valueAt(sound.volume, now) + held) : 0
        const got = levels?.[bar] ?? 0
        expect(Math.abs(got - wanted), `${id}, bar ${bar}, at ${now} s: ${got} of ${wanted} dB`).toBeLessThan(0.3)
      }
    }
    await pass(230)
  }
})

it('has nothing for the bars in a pause, while the sound waits for a file and with the page hidden', async () => {
  const sound = { mediaId: 'm', startSample: at(10), sourceOffsetSamples: 0, speed: 1, volume: flat(0) }
  const { engine, heard } = playEngine({ sound }, 30)
  const page = openPage(engine)
  const listen = async () => {
    await pass(60)
    page.levels('s')
    await pass(1)
    return page.levels('s')
  }
  expect(await listen()).toBeDefined()
  // The Sala still says that it plays, because it goes on by itself when the file arrives.
  heard.transport = 'paused'
  expect(await listen(), 'while the sound waits').toBeUndefined()
  heard.transport = 'playing'
  expect(await listen(), 'when it goes on').toBeDefined()
  engine.emit({ ...engine.room, revision: 2, playback: { ...engine.room.playback!, state: 'paused' } })
  expect(await listen(), 'in a pause').toBeUndefined()
  engine.emit({ ...engine.room, revision: 3, playback: { ...engine.room.playback!, state: 'playing' } })
  expect(await listen(), 'after the pause').toBeDefined()

  look('hidden')
  await pass(100)
  const asked = engine.asked.length
  await pass(5000)
  expect(engine.asked.length, 'requests with the page hidden').toBe(asked)
  // Without news of the engine nobody knows where the sound is.
  expect(page.levels('s'), 'with the page hidden').toBeUndefined()
  look('visible')
  expect(await listen(), 'when the page is seen again').toBeDefined()
})

it('plays the same without bars while a song has no levels, and shows them when they arrive', async () => {
  const sound = { mediaId: 'm', startSample: at(10), sourceOffsetSamples: 0, speed: 1, volume: flat(0) }
  const { engine, heard } = playEngine({ sound }, 30)
  heard.spectrum = 'pending'
  const page = openPage(engine)
  const draw = async (seconds: number) => {
    for (let i = 0; i < seconds * 60; ++i) {
      page.levels('s')
      await pass(1000 / 60)
    }
  }
  await draw(5)
  expect(page.levels('s')).toBeUndefined()
  expect(page.state.playback).toMatchObject({ state: 'playing' })
  expect(page.state.playback!.position).toBeGreaterThan(24.8)
  expect(page.state.notices).toEqual(playing(1).notices)
  expect(heard.ranges.length, 'requests in 5 s').toBeGreaterThan(2)
  expect(heard.ranges.length, 'requests in 5 s').toBeLessThanOrEqual(7)
  heard.spectrum = 'ready'
  await draw(1.5)
  expect(page.levels('s')).toBeDefined()

  // The next song cannot be measured, and asking again would not help.
  heard.spectrum = 'none'
  heard.ranges = []
  engine.emit({ ...engine.room, revision: 2, playback: { ...engine.room.playback!, song: { id: 'a', name: 'a' }, sound: { ...sound, mediaId: 'n' } } })
  for (let i = 0; i < 300; ++i) {
    expect(page.levels('a')).toBeUndefined()
    await pass(1000 / 60)
  }
  expect(heard.ranges).toEqual(['n 0'])
})

it('reads each part of a song only once, whatever changes in the Sala', async () => {
  const sound = { mediaId: 'm', startSample: 0, sourceOffsetSamples: 0, speed: 1, volume: flat(0) }
  const { engine, heard } = playEngine({ startSample: 0, sound }, 0)
  const page = openPage(engine)
  await pass(5)
  for (let i = 0; i < 100 * 60; ++i) {
    page.levels('s')
    // The queue changes, and so does the end of the song.
    if (i % 600 === 0) engine.emit({ ...engine.room, revision: 2 + i,
      playback: { ...engine.room.playback!, endSample: at(110) + i, sound: { ...sound, volume: [[0, 0], [at(110) + i, -120]] } } })
    await pass(1000 / 60)
  }
  expect(page.levels('s')).toBeDefined()
  expect(heard.ranges).toEqual(['m 0', 'm 30', 'm 60', 'm 90'])
})
