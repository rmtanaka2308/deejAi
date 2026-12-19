import { expect, it, vi } from 'vitest'
import { createClient, errorMessage, newId } from './commands'
import type { ChangeEvent, Request } from './contract.generated'

function setup() {
  let receive!: (text: string) => void
  const stop = vi.fn()
  const send = vi.fn(async (_text: string) => JSON.stringify({
    ok: true, revision: 3, canUndo: true, canRedo: false, project: { name: 'Atual' },
  }))
  const client = createClient({ send, listen(fn) { receive = fn; return stop } })
  const notify = vi.fn()
  const onError = vi.fn()
  const unsubscribe = client.subscribe(notify, onError)
  function emit(revision: number) {
    const event: ChangeEvent = { revision, affectedIds: ['master'], canUndo: true, canRedo: false }
    receive(JSON.stringify(event))
  }
  return { client, send, notify, emit, onError, stop, unsubscribe }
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

it('rereads on a gap and ignores late and repeated events', async () => {
  const { emit, send, notify } = setup()
  emit(1)
  emit(1)
  expect(send).not.toHaveBeenCalled()
  emit(3)
  emit(2)
  await vi.waitFor(() => expect(notify).toHaveBeenCalledTimes(2))
  expect(send).toHaveBeenCalledExactlyOnceWith('{"op":"readProject"}')
  expect(notify.mock.lastCall?.[0].project.name).toBe('Atual')
  emit(2)
  emit(3)
  emit(4)
  expect(notify.mock.calls.map(([event]) => event.revision)).toEqual([1, 3, 4])
})

it('uses an explicit read as a baseline for subsequent notifications', async () => {
  const { client, emit, notify, send } = setup()
  await client.read()
  emit(1)
  emit(3)
  emit(4)
  expect(notify.mock.calls.map(([event]) => event.revision)).toEqual([4])
  expect(send).toHaveBeenCalledOnce()
})

it('discards stale reads and releases the subscription', async () => {
  const { send, emit, notify, unsubscribe, stop } = setup()
  let finish!: (s: string) => void
  send.mockImplementationOnce(() => new Promise(resolve => { finish = resolve }))
  emit(2)
  emit(3)
  await vi.waitFor(() => expect(notify).toHaveBeenCalledTimes(1))
  finish(JSON.stringify({ ok: true, revision: 2, project: {} }))
  await new Promise(resolve => setTimeout(resolve, 0))
  expect(notify.mock.calls.map(([event]) => event.revision)).toEqual([3])
  emit(6)
  unsubscribe()
  expect(stop).toHaveBeenCalledOnce()
  await new Promise(resolve => setTimeout(resolve, 0))
  expect(notify).toHaveBeenCalledOnce()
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
