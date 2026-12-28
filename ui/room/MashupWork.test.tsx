// From "Aceitar mashup" to the work of the app (RF-21, RNF-12, #483, #484). The first time, a model has to come from the
// internet, if the person accepts it. The question itself, the focus and the keys need a real page:
// selfTest/testMashupWork.tsx.
import { afterEach, beforeEach, expect, it, vi } from 'vitest'
import { createClient } from '../commands'
import type { Job, Request, RoomStatus, StemModel } from '../contract.generated'
import { brisa, firstMashup, lume, mare } from '../selfTest/firstMashup'
import { bringStemModel } from '../stemModel'
import { createRoom } from './connection'
import { announcement } from './rules'
import { scenes } from './scenes'
import type { RoomAction, RoomState } from './state'
import { show } from './testing'

const pair = { voiceId: mare.id, baseId: lume.id }
const accept: RoomAction = { type: 'makeMashup', ...pair }
const start = (accepted?: true): Request => ({ op: 'startJob', job: { kind: 'download_stem_model', ...accepted && { accepted } } })
const close: Request = { op: 'room', action: { kind: 'cancelMashup' } }
const make: Request = { op: 'room', action: { kind: 'makeMashup', ...pair } }
const downloading = { kind: 'making', step: 'downloading', voice: 'Maré', base: 'Lume', bytes: 84_141_911 }

let leave = () => {}
beforeEach(() => {
  vi.useFakeTimers()
  vi.stubGlobal('document', Object.assign(new EventTarget(), { visibilityState: 'visible' }))
})
afterEach(() => {
  leave()
  vi.useRealTimers()
  vi.unstubAllGlobals()
})
const pass = () => vi.advanceTimersByTimeAsync(1)

/** The choice of the pair is open. `answer` is what the person says about the model. */
async function open({ model, answer = true }: { model?: Partial<StemModel>, answer?: boolean | Promise<boolean> } = {}) {
  const app = firstMashup({}, model), client = createClient(app.transport)
  const ask = vi.fn(async (_: StemModel) => answer)
  const room = createRoom(app.transport, (show, stop) => bringStemModel(client, ask, show, stop))
  const shown: RoomState['mashup'][] = []
  leave = room.subscribe(() => shown.push(room.state()!.mashup))
  await pass()
  room.act({ type: 'chooseMashup' })
  await pass()
  app.asked()
  return {
    app, ask, press: room.act,
    /** Every mashup that was on the screen until now. */
    shown,
    get state() { return room.state()! },
    async act(action: RoomAction) { room.act(action); await pass() },
    async change(next: Partial<RoomStatus>) { app.change(next); await pass() },
    async download(next: Partial<Job>) { app.download(next); await pass() },
  }
}

it('downloads the model before the first mashup, and then goes on by itself', async () => {
  const sala = await open(), { app, ask, act, download, shown } = sala
  await act(accept)
  expect(ask).toHaveBeenCalledOnce()
  // The queue comes back while the person waits, so the choice is over.
  expect(app.asked()).toEqual([start(true), close])
  expect(sala.state.mashup).toEqual({ ...downloading, progress: 0 })
  await download({ progress: 0.42 })
  expect(sala.state.mashup).toEqual({ ...downloading, progress: 0.42 })
  expect(app.asked()).toEqual([])
  await download({ state: 'done', progress: 1 })
  expect(app.asked()).toEqual([make])
  expect(sala.state.mashup).toMatchObject({ kind: 'making', step: 'separating', voice: 'Maré', base: 'Lume' })
  // From the first step to the last, the work is always there.
  const works = shown.map(mashup => mashup?.kind === 'making')
  expect(works.slice(works.indexOf(true))).not.toContain(false)
})

it('asks nothing of who has the model, and joins a download that goes on', async () => {
  const ready = await open({ model: { state: 'ready', accepted: true } })
  await ready.act(accept)
  expect(ready.app.asked()).toEqual([make])
  leave()

  const { app, ask, act, download } = await open({ model: { state: 'downloading', accepted: true, jobId: 'j1' } })
  await act(accept)
  expect(app.asked()).toEqual([close])
  await download({ state: 'done' })
  expect(app.asked()).toEqual([make])
  for (const question of [ready.ask, ask]) expect(question).not.toHaveBeenCalled()
})

it('starts nothing when the person refuses, and leaves the choice as it was', async () => {
  const sala = await open({ answer: false }), choice = sala.state.mashup
  await sala.act(accept)
  expect(sala.app.asked()).toEqual([])
  expect(sala.state.mashup).toBe(choice)
  expect(sala.state.notices).toMatchObject([{ tone: 'info', text: 'Nada foi baixado.', actions: ['dismiss'] }])
  await sala.act(accept)
  expect(sala.ask).toHaveBeenCalledTimes(2)
})

it('stops the download when the person cancels, and never starts the mashup', async () => {
  const sala = await open(), { app, act, download } = sala
  await act(accept)
  await download({ progress: 0.3 })
  app.asked()
  await act({ type: 'cancelMashup' })
  expect(app.asked()).toEqual([{ op: 'cancelJob', jobId: 'j1' }, close])
  // The app takes a moment to stop, and what it still says is late.
  await download({ progress: 0.4 })
  expect(sala.state.mashup).toBeUndefined()
  expect(sala.state.notices).toMatchObject([{ tone: 'info', text: 'Nada foi baixado.', actions: ['dismiss'] }])
  await download({ state: 'cancelled' })
  expect(app.asked()).toEqual([])

  // Whoever changes their mind does not have to read the terms again.
  await act(accept)
  expect(sala.ask).toHaveBeenCalledOnce()
  expect(app.asked()).toEqual([start()])
  expect(sala.state).toMatchObject({ mashup: downloading, notices: [] })
})

it('says why the download failed, and tries the same pair again', async () => {
  const sala = await open(), { app, act, download } = sala
  const text = 'Não foi possível baixar o modelo. Confira a internet e tente de novo.'
  await act(accept)
  app.asked()
  await download({ state: 'failed', error: { code: 'JobUnavailable', path: 'job', message: text } })
  expect(app.asked()).toEqual([])
  expect(sala.state.mashup).toBeUndefined()
  expect(sala.state.notices).toMatchObject([{ tone: 'error', text, actions: ['retry', 'dismiss'] }])
  await act({ type: 'retryNotice', noticeId: sala.state.notices[0].id })
  expect(sala.state).toMatchObject({ mashup: downloading, notices: [] })
  await download({ state: 'done' })
  expect(app.asked()).toEqual([start(), make])
  expect(sala.ask).toHaveBeenCalledOnce()
})

it('starts once, however fast the person presses', async () => {
  let answer!: (accepted: boolean) => void
  const { app, ask, press, act, download } = await open({ answer: new Promise(done => { answer = done }) })
  press(accept)
  await act(accept)
  await act(accept)
  expect(ask).toHaveBeenCalledOnce()
  answer(true)
  await act(accept)
  await download({ state: 'done' })
  expect(app.asked()).toEqual([start(true), close, make])
})

const { ready: _, ...played } = mare
it.each<[string, Partial<RoomStatus>, boolean]>([
  ['the voice has already played', { queue: [lume, brisa], played: [played] }, true],
  ['the voice left the queue', { queue: [lume, brisa] }, false],
  ['the base left the queue', { queue: [mare, brisa] }, false],
  ['another project was opened', { queue: [{ ...mare, id: 'o1' }, { ...lume, id: 'o2' }] }, false],
])('knows what to do after the download when %s', async (_, next, goesOn) => {
  const sala = await open(), { app, act, change, download } = sala
  await act(accept)
  app.asked()
  await change(next)
  // The model is of this computer and not of the project, so it keeps coming and can still be cancelled.
  expect(sala.state.mashup).toMatchObject(downloading)
  await download({ state: 'done' })
  expect(app.asked()).toEqual(goesOn ? [make] : [])
  if (goesOn) return
  expect(sala.state.mashup).toBeUndefined()
  expect(sala.state.notices).toMatchObject([{
    tone: 'warning', text: 'O modelo está pronto, mas o par escolhido não está mais na Sala. Escolha outro.', actions: ['dismiss'],
  }])
})

it('says why the app refuses the pair after the download, over the queue', async () => {
  const sala = await open(), message = 'As velocidades são distantes, e as batidas brigariam.'
  await sala.act(accept)
  sala.app.instead = ({ op }) => op === 'room'
    ? { ok: false, revision: 0, canUndo: false, canRedo: false, error: { code: 'InvalidTarget', path: 'action', message } } : undefined
  await sala.download({ state: 'done' })
  expect(sala.state.mashup).toBeUndefined()
  expect(sala.state.notices).toMatchObject([{ text: message, actions: ['dismiss'] }])
})

it('does not ask for the model when there is a single song to choose', async () => {
  const { app, ask, act } = await open()
  await act({ type: 'makeMashup', voiceId: mare.id, baseId: mare.id })
  // The app says that it takes two.
  expect(app.asked()).toEqual([{ op: 'room', action: { kind: 'makeMashup', voiceId: mare.id, baseId: mare.id } }])
  expect(ask).not.toHaveBeenCalled()
})

it('does not start a mashup of who left the choice before the app answered', async () => {
  const { app, press, act } = await open({ model: { state: 'ready', accepted: true } })
  press(accept)
  await act({ type: 'cancelMashup' })
  expect(app.asked()).toEqual([close])
})

it.each([false, true])('learns that the download ended while the page was hidden, also when the app forgot it: %s', async forgot => {
  const { app, act } = await open()
  await act(accept)
  app.asked()
  app.download({ state: 'done' }, false)
  if (forgot) app.forget()
  document.dispatchEvent(new Event('visibilitychange'))
  await pass()
  expect(app.asked()).toEqual([make])
})

it('lets the person try again when the app does not answer', async () => {
  const sala = await open()
  sala.app.instead = ({ op }) => {
    if (op === 'readStemModel') throw new Error('gone')
    return undefined
  }
  await sala.act(accept)
  expect(sala.state.notices).toMatchObject([{ tone: 'error', text: 'Algo deu errado no deejAi. Tente de novo.', actions: ['retry', 'dismiss'] }])
  sala.app.instead = undefined
  await sala.act({ type: 'retryNotice', noticeId: sala.state.notices[0].id })
  expect(sala.state).toMatchObject({ mashup: downloading, notices: [] })
})

it('shows the download where the rest of the work will be', () => {
  const { state } = scenes.downloading, page = show(state), title = 'Baixando o modelo · 84 MB'
  expect(page.text).toContain(title + ' Voz de Maré com a base de Lume 42%')
  expect(page.html).toMatch(new RegExp(`<progress[^>]*aria-label="${title}"[^>]*value="42"[^>]*max="100"`))
  expect(page.click('Cancelar')).toEqual([{ type: 'cancelMashup' }])
  const busy = 'Espere o download terminar ou cancele para escolher outro par.'
  expect(page.button('Mashup').props).toMatchObject({ 'aria-disabled': true, 'data-tip': busy })
  expect(page.explanation('Mashup')).toBe(busy)
  expect(page.click('Mashup')).toEqual([])

  expect(announcement(scenes.mashup.state, state)).toBe(title + '.')
  expect(announcement(state, { ...state, mashup: { ...state.mashup, progress: 0.43 } })).toBe('')
  expect(announcement(state, scenes.separating.state)).toBe('Separando as músicas.')
})

it('asks for songs when the last one leaves, and does not hide the work', () => {
  const none = { playback: undefined, played: undefined, queue: [] }
  const choosing = show({ ...scenes.mashup.state, ...none }), working = show({ ...scenes.separating.state, ...none })
  for (const { text } of [choosing, working]) expect(text).toContain('Comece com suas músicas')
  expect(choosing.names).not.toContain('Aceitar mashup')
  expect(working.text).toContain('Separando as músicas')
  expect(working.text).not.toContain('Preparando')
})
