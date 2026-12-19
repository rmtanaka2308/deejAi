import { afterEach, expect, it, vi } from 'vitest'
import { createClient, errorMessage, newId } from './commands'
import type { ChangeEvent, Request } from './contract.generated'

afterEach(() => vi.unstubAllGlobals())

const tick = () => new Promise(resolve => setTimeout(resolve, 0))
const snapshot = (revision: number, id = 'A') => JSON.stringify({
  ok: true, revision, canUndo: revision > 0, canRedo: false, project: { id, name: 'Atual' },
})
const event = (revision: number, projectId = 'A'): ChangeEvent =>
  ({ projectId, revision, affectedIds: ['master'], canUndo: true, canRedo: false })

function deferred() {
  let resolve!: (response: string) => void
  const promise = new Promise<string>(done => { resolve = done })
  return { promise, resolve }
}

function setup() {
  const listeners = new Set<(text: string) => void>()
  const stop = vi.fn()
  const send = vi.fn(async (_text: string) => snapshot(0))
  const client = createClient({ send, listen(event, fn) {
    expect(event).toBe('projectChanged')
    listeners.add(fn)
    return () => { listeners.delete(fn); stop() }
  } })
  const notify = vi.fn()
  const onError = vi.fn()
  const receive = (text: string) => listeners.forEach(fn => fn(text))
  const emit = (revision: number, id = 'A') => receive(JSON.stringify(event(revision, id)))
  const subscribe = () => client.subscribe(notify, onError)
  const revisions = () => notify.mock.calls.map(([value]) => value.revision)
  return { client, send, notify, emit, receive, onError, stop, subscribe, revisions }
}

it('sends all operations as JSON and generates lower-case v4 UUIDs', async () => {
  const { client, send } = setup()
  const id = newId()
  expect(id).toMatch(/^[a-f0-9]{8}-[a-f0-9]{4}-4[a-f0-9]{3}-[89ab][a-f0-9]{3}-[a-f0-9]{12}$/)
  const command = { kind: 'add_track', id, name: 'Voz' } as const
  await client.execute(command)
  await client.group('Grupo', [command])
  await client.beginTransaction('Volume')
  await client.commitTransaction()
  await client.undo()
  await client.redo()
  await client.read()
  expect(send.mock.calls.map(([text]) => JSON.parse(text))).toEqual([
    { op: 'execute', command }, { op: 'executeGroup', label: 'Grupo', commands: [command] },
    { op: 'beginTransaction', label: 'Volume' }, { op: 'commitTransaction' },
    { op: 'undo' }, { op: 'redo' }, { op: 'readProject' },
  ] satisfies Request[])
})

it('reads an initial snapshot and ignores repeated and late events after a gap', async () => {
  const { emit, send, notify, revisions, subscribe } = setup()
  subscribe()
  await tick()
  expect(notify.mock.lastCall?.[0].project.id).toBe('A')
  emit(1)
  emit(1)
  expect(send).toHaveBeenCalledOnce()
  send.mockResolvedValue(snapshot(3))
  emit(3)
  emit(2)
  await tick()
  expect(send).toHaveBeenCalledTimes(2)
  expect(notify.mock.lastCall?.[0].project.name).toBe('Atual')
  emit(2)
  emit(3)
  emit(4)
  expect(revisions()).toEqual([0, 1, 3, 4])
})

it.each([0, 1, 2])('reloads when another project starts at revision %i', async revision => {
  const { emit, send, notify, subscribe } = setup()
  subscribe()
  await tick()
  emit(1)
  send.mockResolvedValue(snapshot(revision, 'B'))
  emit(revision, 'B')
  await tick()
  expect(notify.mock.lastCall?.[0].project?.id).toBe('B')
  emit(revision + 1, 'B')
  expect(notify.mock.lastCall?.[0]).toEqual(event(revision + 1, 'B'))
})

it('accepts the open project when the event names one already closed', async () => {
  const { emit, send, revisions, notify, onError, subscribe } = setup()
  subscribe()
  await tick()
  // B was replaced by C before the read, and the event for C never arrived.
  send.mockResolvedValue(snapshot(0, 'C'))
  emit(0, 'B')
  await tick()
  expect(notify.mock.lastCall?.[0].project?.id).toBe('C')
  // A late event from the first project must not disturb the current one.
  emit(1, 'A')
  await tick()
  expect(onError).not.toHaveBeenCalled()
  expect(revisions()).toEqual([0, 0])
  emit(1, 'C')
  expect(notify.mock.lastCall?.[0]).toEqual(event(1, 'C'))
})

it('rereads when the project changes during a read', async () => {
  const { emit, send, revisions, notify, onError, subscribe } = setup()
  subscribe()
  await tick()
  const pending = deferred()
  send.mockReturnValueOnce(pending.promise).mockResolvedValue(snapshot(0, 'C'))
  emit(0, 'B')
  emit(0, 'C')
  pending.resolve(snapshot(0, 'B'))
  await tick()
  expect(notify.mock.lastCall?.[0].project?.id).toBe('C')
  expect(revisions()).toEqual([0, 0])
  expect(onError).not.toHaveBeenCalled()
})

it('grants a full retry to a target that arrives during a read', async () => {
  const { emit, send, revisions, onError, subscribe } = setup()
  send.mockResolvedValueOnce(snapshot(0)).mockResolvedValueOnce(snapshot(1)).mockResolvedValue(snapshot(2))
  subscribe()
  emit(2)
  await tick()
  expect(onError).not.toHaveBeenCalled()
  expect(revisions()).toEqual([2])
})

it('isolates two subscriptions from concurrent explicit reads', async () => {
  const { client, subscribe, send, emit, revisions, onError } = setup()
  const other = vi.fn()
  subscribe()
  client.subscribe(other, onError)
  await tick()
  const pending = deferred()
  send.mockReturnValueOnce(pending.promise).mockResolvedValue(snapshot(3))
  emit(3)
  await client.read()
  pending.resolve(snapshot(3))
  await tick()
  send.mockResolvedValue(snapshot(4))
  await client.read()
  emit(4)
  expect(revisions()).toEqual([0, 3, 4])
  expect(other.mock.calls.map(([change]) => change.revision)).toEqual([0, 3, 4])
})

it('coalesces events during the initial read and ignores events covered by the result', async () => {
  const { subscribe, send, emit, revisions } = setup()
  const pending = deferred()
  send.mockReturnValueOnce(pending.promise).mockResolvedValue(snapshot(6))
  subscribe()
  emit(1)
  emit(3)
  emit(6)
  emit(4)
  expect(send).toHaveBeenCalledOnce()
  expect(revisions()).toEqual([])
  pending.resolve(snapshot(2))
  await tick()
  emit(6)
  expect(send).toHaveBeenCalledTimes(2)
  expect(revisions()).toEqual([6])
})

it('retains changes arriving while the initial read fails', async () => {
  const { subscribe, send, emit, revisions, onError } = setup()
  const first = deferred()
  send.mockReturnValueOnce(first.promise).mockResolvedValue(snapshot(2))
  subscribe()
  emit(2)
  first.resolve(JSON.stringify({ ok: false, revision: 0, error: { code: 'InvalidValue' } }))
  await tick()
  expect(onError).toHaveBeenCalledOnce()
  expect(revisions()).toEqual([2])
})

it('discards stale reads and releases the subscription', async () => {
  const { send, emit, subscribe, stop, revisions, onError } = setup()
  const unsubscribe = subscribe()
  await tick()
  emit(1)
  emit(3)
  await tick()
  expect(send).toHaveBeenCalledTimes(3)
  expect(revisions()).toEqual([0, 1])
  expect(onError).toHaveBeenCalledOnce()
  const pending = deferred()
  send.mockReturnValueOnce(pending.promise)
  emit(6)
  expect(send).toHaveBeenCalledTimes(4)
  unsubscribe()
  pending.resolve(snapshot(6))
  await tick()
  expect(stop).toHaveBeenCalledOnce()
  expect(revisions()).toEqual([0, 1])
})

it.each(['transport', 'engine'])('reports %s failure before comparing revisions and retries', async kind => {
  const { send, subscribe, emit, onError, revisions } = setup()
  subscribe()
  await tick()
  emit(1)
  const error = { code: 'InvalidValue', message: 'Invalid', path: 'op' }
  if (kind === 'transport') send.mockRejectedValueOnce(error)
  else send.mockResolvedValueOnce(JSON.stringify({ ok: false, revision: 0, error }))
  emit(3)
  await tick()
  expect(onError).toHaveBeenCalledWith(error)
  send.mockResolvedValue(snapshot(3))
  emit(3)
  await tick()
  expect(revisions()).toEqual([0, 1, 3])
})

it.each(['{', '{}', 'null', JSON.stringify({ ...event(1), revision: '1' }),
  JSON.stringify({ ...event(1), affectedIds: [false] })])('recovers after malformed event %s', async text => {
  const { receive, subscribe, send, revisions, onError } = setup()
  subscribe()
  await tick()
  send.mockResolvedValue(snapshot(1))
  expect(() => receive(text)).not.toThrow()
  await tick()
  expect(onError).toHaveBeenCalledOnce()
  expect(revisions()).toEqual([0, 1])
})

it('contains throwing callbacks and lets the next listener run', async () => {
  const { subscribe, client, emit, notify, onError } = setup()
  const other = vi.fn()
  subscribe()
  client.subscribe(other, onError)
  await tick()
  const error = new Error('notify')
  notify.mockImplementationOnce(() => { throw error })
  onError.mockImplementationOnce(() => { throw new Error('onError') })
  expect(() => emit(1)).not.toThrow()
  expect(onError).toHaveBeenCalledWith(error)
  expect(other.mock.lastCall?.[0]).toEqual(event(1))
  emit(2)
  expect(notify.mock.lastCall?.[0]).toEqual(event(2))
})

it('refreshes when visible and removes the listener on unsubscribe', async () => {
  const doc = Object.assign(new EventTarget(), { visibilityState: 'hidden' })
  vi.stubGlobal('document', doc)
  const { subscribe, send, revisions } = setup()
  const unsubscribe = subscribe()
  await tick()
  send.mockClear().mockResolvedValue(snapshot(5))
  doc.dispatchEvent(new Event('visibilitychange'))
  expect(send).not.toHaveBeenCalled()
  doc.visibilityState = 'visible'
  doc.dispatchEvent(new Event('visibilitychange'))
  await tick()
  expect(revisions()).toEqual([0, 5])
  unsubscribe()
  doc.dispatchEvent(new Event('visibilitychange'))
  expect(send).toHaveBeenCalledOnce()
})

it('commits on failure and keeps the original exception even when cleanup fails', async () => {
  const { client, send } = setup()
  const error = new Error('drag')
  await expect(client.withTransaction('Drag', async () => {
    send.mockRejectedValueOnce(new Error('commit'))
    throw error
  })).rejects.toBe(error)
  expect(send.mock.calls.map(([text]) => JSON.parse(text).op)).toEqual(['beginTransaction', 'commitTransaction'])
})

it('returns the result and never commits a transaction it did not open', async () => {
  const { client, send } = setup()
  await expect(client.withTransaction('Drag', () => 42)).resolves.toBe(42)
  const error = { code: 'GroupAlreadyActive' }
  send.mockResolvedValueOnce(JSON.stringify({ ok: false, error }))
  const fn = vi.fn()
  await expect(client.withTransaction('Drag', fn)).rejects.toEqual(error)
  expect(fn).not.toHaveBeenCalled()
  expect(send).toHaveBeenCalledTimes(3)
})

it('preserves engine errors and explains them in Portuguese', async () => {
  const { send, client } = setup()
  send.mockResolvedValueOnce(JSON.stringify({ ok: false, revision: 0,
    error: { code: 'NoActiveGroup', path: 'op', message: 'No active transaction' } }))
  const response = await client.commitTransaction()
  expect(response.ok).toBe(false)
  if (!response.ok) expect(errorMessage(response.error.code)).toBe('Não há edição em andamento.')
  expect(errorMessage('MissingField')).toBe('Falta uma informação necessária.')
})
