import { afterEach, expect, it, vi } from 'vitest'
import { createClient, errorMessage, isFinished } from './commands'
import type { Job, Request } from './contract.generated'

afterEach(() => vi.unstubAllGlobals())

const tick = () => new Promise(resolve => setTimeout(resolve, 0))
const job = (id: string, revision: number, extra: Partial<Job> = {}): Job =>
  ({ id, revision, kind: 'self_test', state: 'running', cancellable: true, ...extra })
const list = (jobsRevision: number, ...jobs: Job[]) =>
  JSON.stringify({ ok: true, revision: 0, canUndo: false, canRedo: false, jobs, jobsRevision })

function deferred() {
  let resolve!: (response: string) => void
  const promise = new Promise<string>(done => { resolve = done })
  return { promise, resolve }
}

function setup() {
  const listeners = new Set<(text: string) => void>()
  const send = vi.fn(async (_text: string) => list(0))
  const client = createClient({ send, listen(event, receive) {
    expect(event).toBe('jobChanged')
    listeners.add(receive)
    return () => listeners.delete(receive)
  } })
  const notify = vi.fn<(jobs: Job[]) => void>()
  const onError = vi.fn()
  const receive = (text: string) => listeners.forEach(fn => fn(text))
  const emit = (value: Job) => receive(JSON.stringify(value))
  const subscribe = () => client.subscribeJobs(notify, onError)
  const latest = () => notify.mock.lastCall?.[0].map(({ id, revision }) => id + revision)
  return { client, send, notify, onError, receive, emit, subscribe, latest, listeners }
}

it('sends the job requests as JSON', async () => {
  const { client, send } = setup()
  const request = { kind: 'self_test', steps: 2, stepMs: 0, fail: false } as const
  await client.startJob(request)
  await client.listJobs()
  await client.cancelJob('a')
  expect(send.mock.calls.map(([text]) => JSON.parse(text))).toEqual([
    { op: 'startJob', job: request }, { op: 'listJobs' }, { op: 'cancelJob', jobId: 'a' },
  ] satisfies Request[])
})

it('asks for the analysis of a song, whole or in part', async () => {
  const { client, send } = setup()
  await client.startJob({ kind: 'analyze_media', mediaId: 'a' })
  await client.readAnalysis('a')
  await client.readAnalysis('a', { startSample: 0, endSample: 48000 })
  expect(send.mock.calls.map(([text]) => JSON.parse(text))).toEqual([
    { op: 'startJob', job: { kind: 'analyze_media', mediaId: 'a' } },
    { op: 'readAnalysis', mediaId: 'a' },
    { op: 'readAnalysis', mediaId: 'a', range: { startSample: 0, endSample: 48000 } },
  ] satisfies Request[])
})

it('recovers the active jobs when the page loads and follows them', async () => {
  const { send, emit, subscribe, notify, latest } = setup()
  send.mockResolvedValue(list(4, job('a', 2), job('b', 4)))
  subscribe()
  await tick()
  expect(latest()).toEqual(['a2', 'b4'])
  emit(job('a', 5, { progress: 0.5 }))
  emit(job('c', 6, { state: 'queued' }))
  expect(latest()).toEqual(['a5', 'b4', 'c6'])
  // Late and repeated events change nothing.
  const calls = notify.mock.calls.length
  emit(job('a', 3))
  emit(job('a', 5))
  expect(notify).toHaveBeenCalledTimes(calls)
  expect(send).toHaveBeenCalledOnce()
})

it('keeps events newer than the list being read and drops forgotten jobs', async () => {
  const { send, emit, subscribe, latest, notify } = setup()
  const first = deferred()
  send.mockReturnValueOnce(first.promise)
  subscribe()
  emit(job('old', 1, { state: 'done', cancellable: false }))
  emit(job('a', 5, { state: 'done', cancellable: false }))
  emit(job('new', 6))
  expect(notify).not.toHaveBeenCalled()
  first.resolve(list(4, job('a', 4)))
  await tick()
  expect(latest()).toEqual(['a5', 'new6'])
  expect(isFinished(notify.mock.lastCall![0][0])).toBe(true)
})

it('reports a failed reading and recovers with the next event', async () => {
  const { send, emit, subscribe, latest, onError } = setup()
  const error = { code: 'JobUnavailable', path: 'op', message: '' } as const
  send.mockResolvedValueOnce(JSON.stringify({ ok: false, revision: 0, error }))
    .mockResolvedValue(list(2, job('a', 1), job('b', 2)))
  subscribe()
  await tick()
  expect(onError).toHaveBeenCalledWith(error)
  emit(job('b', 2))
  await tick()
  expect(latest()).toEqual(['a1', 'b2'])
})

it('tries again when the first reading fails after an event arrived', async () => {
  const { send, emit, subscribe, latest, onError } = setup()
  const first = deferred()
  send.mockReturnValueOnce(first.promise).mockResolvedValue(list(2, job('a', 1), job('b', 2)))
  subscribe()
  emit(job('b', 2))
  first.resolve('{')
  await tick()
  expect(onError).toHaveBeenCalledOnce()
  expect(send).toHaveBeenCalledTimes(2)
  expect(latest()).toEqual(['a1', 'b2'])
})

it('reads once more when asked again during a reading', async () => {
  const doc = Object.assign(new EventTarget(), { visibilityState: 'visible' })
  vi.stubGlobal('document', doc)
  const { send, receive, subscribe, latest } = setup()
  const first = deferred()
  send.mockReturnValueOnce(first.promise).mockResolvedValue(list(2, job('a', 2)))
  subscribe()
  doc.dispatchEvent(new Event('visibilitychange'))
  receive('{')
  expect(send).toHaveBeenCalledOnce()
  first.resolve(list(1, job('a', 1)))
  await tick()
  expect(send).toHaveBeenCalledTimes(2)
  expect(latest()).toEqual(['a2'])
})

it.each(['{', 'null', '{}', JSON.stringify({ ...job('a', 1), kind: '' }), JSON.stringify(job('a', -1)), JSON.stringify({ ...job('a', 1), state: 'lost' }),
  JSON.stringify({ ...job('a', 1), progress: 'half' })])('reads the list again after the invalid event %s', async text => {
  const { send, receive, subscribe, onError, latest } = setup()
  subscribe()
  await tick()
  send.mockResolvedValue(list(1, job('a', 1)))
  expect(() => receive(text)).not.toThrow()
  await tick()
  expect(onError).toHaveBeenCalledOnce()
  expect(latest()).toEqual(['a1'])
})

it('reads again when visible and stops after unsubscribing', async () => {
  const doc = Object.assign(new EventTarget(), { visibilityState: 'visible' })
  vi.stubGlobal('document', doc)
  const { send, subscribe, notify, latest, listeners } = setup()
  const unsubscribe = subscribe()
  await tick()
  send.mockResolvedValue(list(3, job('a', 3)))
  doc.dispatchEvent(new Event('visibilitychange'))
  await tick()
  expect(latest()).toEqual(['a3'])
  const pending = deferred()
  send.mockReturnValueOnce(pending.promise)
  doc.dispatchEvent(new Event('visibilitychange'))
  const calls = notify.mock.calls.length
  unsubscribe()
  pending.resolve(list(4, job('a', 4)))
  await tick()
  doc.dispatchEvent(new Event('visibilitychange'))
  expect(notify).toHaveBeenCalledTimes(calls)
  expect(send).toHaveBeenCalledTimes(3)
  expect(listeners.size).toBe(0)
})

it('isolates callbacks that throw and hands out independent lists', async () => {
  const { subscribe, emit, notify, onError, latest } = setup()
  subscribe()
  await tick()
  const error = new Error('notify')
  notify.mockImplementationOnce(jobs => { jobs.length = 0; throw error })
  onError.mockImplementationOnce(() => { throw new Error('onError') })
  expect(() => emit(job('a', 1))).not.toThrow()
  expect(onError).toHaveBeenCalledWith(error)
  emit(job('b', 2))
  expect(latest()).toEqual(['a1', 'b2'])
})

it('explains the job errors in Portuguese', () => {
  expect(errorMessage('SessionChanged')).toBe('O projeto foi trocado antes do fim. Tente de novo.')
})
