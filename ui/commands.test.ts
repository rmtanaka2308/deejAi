import { afterEach, expect, it, vi } from 'vitest'
import { createClient, errorMessage, newId } from './commands'
import type {
  ChangeEvent, Clip, Effect, Mixer, ProjectChanges, ProjectSnapshot, QueueEntry, Request, Transition,
} from './contract.generated'

afterEach(() => vi.unstubAllGlobals())

const tick = () => new Promise(resolve => setTimeout(resolve, 0))
// The master volume tells the revision, so an outdated project never passes for the current one.
const project = (revision: number, id = 'A'): ProjectSnapshot => ({
  id, name: 'Atual', formatVersion: 1, sampleRate: 48000, tempo: { bpm: 120, timeSignature: [4, 4] },
  media: [], tracks: [], buses: [], master: { volumeDb: 0 - revision, effects: [] },
})
const snapshot = (revision: number, id = 'A') => JSON.stringify({
  ok: true, revision, canUndo: revision > 0, canRedo: false, project: project(revision, id),
})
const nothing: ProjectChanges = {
  removed: [], media: [], tracks: [], buses: [], effects: [], clips: [], curves: [], transitions: [],
  queue: [],
}
const event = (revision: number, projectId = 'A', changes: ProjectChanges = { ...nothing, masterVolumeDb: 0 - revision }) =>
  ({ projectId, revision, affectedIds: ['master'], canUndo: true, canRedo: false, changes }) satisfies ChangeEvent
// What a subscriber gets for that event: the whole project, and not how it was assembled.
const update = (revision: number, projectId = 'A') => {
  const { changes: _, ...rest } = event(revision, projectId)
  return { ...rest, project: project(revision, projectId) }
}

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
  const revisions = () => notify.mock.calls.map(([value]) => {
    expect(value.project).toStrictEqual(project(value.revision, value.projectId))
    return value.revision
  })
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
  expect(notify.mock.lastCall?.[0]).toStrictEqual(update(revision + 1, 'B'))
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
  expect(notify.mock.lastCall?.[0]).toStrictEqual(update(1, 'C'))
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
  JSON.stringify({ ...event(1), affectedIds: [false] }), JSON.stringify({ ...event(1), changes: null }),
  JSON.stringify({ ...event(1), changes: {} }),
  // It names a place that this project does not have, so something was lost before it.
  JSON.stringify(event(1, 'A', { ...nothing, buses: [{ index: 1, item: { id: 'b', name: 'B', mixer: {} as Mixer } }] })),
  JSON.stringify(event(1, 'A', { ...nothing, curves: [{ targetId: 't', param: 'volumeDb', points: [] }] })),
])('recovers after malformed event %s', async text => {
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
  expect(other.mock.lastCall?.[0]).toStrictEqual(update(1))
  emit(2)
  expect(notify.mock.lastCall?.[0]).toStrictEqual(update(2))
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

it('reads the project again when the event does not tell what changed', async () => {
  const { receive, emit, subscribe, send, revisions, onError } = setup()
  subscribe()
  await tick()
  send.mockResolvedValue(snapshot(1))
  const { changes: _, ...large } = event(1)
  receive(JSON.stringify(large))
  await tick()
  expect(send).toHaveBeenCalledTimes(2)
  emit(2)
  expect(send).toHaveBeenCalledTimes(2)
  expect(revisions()).toEqual([0, 1, 2])
  expect(onError).not.toHaveBeenCalled()
})

function deepFreeze<T>(value: T): T {
  if (value && typeof value === 'object' && !Object.isFrozen(value)) Object.values(Object.freeze(value)).forEach(deepFreeze)
  return value
}

// These never come alone in an event, only inside the object they belong to.
const inner = ['stretch', 'params', 'points', 'timeSignature']

// Every object of a project by its place, with ids instead of positions.
function parts(value: unknown, path = '', found = new Map<string, object>()) {
  if (value && typeof value === 'object') {
    found.set(path, value)
    for (const [key, child] of Object.entries(value))
      if (!inner.includes(key)) parts(child, path + '/' + (Array.isArray(value) ? child?.id ?? child?.param ?? key : key), found)
  }
  return found
}

// Follows a project from one reading on, without ever reading again. What it delivers is frozen.
async function follow(initial: ProjectSnapshot) {
  const { subscribe, send, receive, notify, onError } = setup()
  send.mockResolvedValue(JSON.stringify({ ok: true, revision: 0, canUndo: false, canRedo: false, project: initial }))
  subscribe()
  await tick()
  let revision = 0
  let current: ProjectSnapshot = deepFreeze(notify.mock.lastCall?.[0].project)
  return {
    hear(changes: ProjectChanges, expected: ProjectSnapshot) {
      receive(JSON.stringify(event(++revision, initial.id, changes)))
      expect(onError).not.toHaveBeenCalled()
      expect(send).toHaveBeenCalledOnce()
      const next: ProjectSnapshot = deepFreeze(notify.mock.lastCall?.[0].project)
      expect(next).toStrictEqual(expected)
      // The screen compares by reference, so an object is only new when something inside it is.
      const before = parts(current)
      for (const [path, part] of parts(next)) {
        const old = before.get(path)
        if (old && old !== part) expect(part, path).not.toStrictEqual(old)
      }
      current = next
    },
  }
}

const mixer: Mixer = { volumeDb: 0, pan: 0, mute: false, solo: false, output: 'master' }

it('applies the event documented in the contract', async () => {
  // The same text the engine sends in contract/ChangeEventTests.cpp.
  const changes = '{"buses":[],"clips":[{"index":0,"item":{"fadeInBeats":0,"fadeOutBeats":0,"id":"00000000-0000-4000-8000-000000000004","lengthSamples":96000,"mediaId":"00000000-0000-4000-8000-000000000001","sourceOffsetSamples":0,"startBeat":8},"trackId":"00000000-0000-4000-8000-000000000003"}],' +
    '"curves":[{"param":"volumeDb","points":[],"targetId":"00000000-0000-4000-8000-000000000002"}],"effects":[],"masterVolumeDb":-3,"media":[],"queue":[],"removed":["00000000-0000-4000-8000-000000000005"],"tracks":[],"transitions":[]}'
  const id = (n: number) => '00000000-0000-4000-8000-00000000000' + n
  const clip: Clip = { id: id(4), mediaId: id(1), startBeat: 8, sourceOffsetSamples: 0, lengthSamples: 96000,
    fadeInBeats: 0, fadeOutBeats: 0 }
  const before = project(0)
  const first = { id: id(2), name: 'A', mixer, effects: [] }
  const second = { id: id(3), name: 'B', mixer, effects: [], clips: [] }
  before.tracks = [{ ...first, automation: [{ param: 'volumeDb', points: [[0, 0], [8, -12]] }],
    clips: [{ ...clip, startBeat: 0, stretch: { speed: 1.25 } }, { ...clip, id: id(5), startBeat: 4 }] }, second]
  const client = await follow(before)
  client.hear(JSON.parse(changes), { ...before, master: { volumeDb: -3, effects: [] },
    tracks: [{ ...first, clips: [] }, { ...second, clips: [clip] }] })
})

it('starts a track made again with the same id empty', async () => {
  const before = project(0)
  before.tracks = [{ id: 't', name: 'A', mixer, effects: [{ id: 'e', type: 'eq3', params: {} }],
    clips: [{ id: 'c', mediaId: 'm', startBeat: 0, sourceOffsetSamples: 0, lengthSamples: 96000, fadeInBeats: 0, fadeOutBeats: 0 }],
    automation: [{ param: 'volumeDb', points: [[0, 0]] }] }]
  const client = await follow(before)
  client.hear({ ...nothing, removed: ['t'], tracks: [{ index: 0, item: { id: 't', name: 'A', mixer } }] },
    { ...before, tracks: [{ id: 't', name: 'A', mixer, effects: [], clips: [] }] })
})

it('keeps every object that the event sends again without a change', async () => {
  const before: ProjectSnapshot = {
    ...project(0),
    media: [{ durationSamples: 480000, hash: '', id: 'm', path: 'a.wav' }],
    tracks: [{ id: 't', name: 'A', mixer, effects: [{ id: 'e', params: { lowGainDb: 1 }, type: 'eq3' }],
      clips: [{ fadeInBeats: 0, fadeOutBeats: 0, id: 'c', lengthSamples: 96000, mediaId: 'm', sourceOffsetSamples: 0, startBeat: 8 }],
      automation: [{ param: 'volumeDb', points: [[0, 0], [8, -12]] }] }],
    buses: [{ id: 'b', name: 'B', mixer, effects: [] }],
    transitions: [{ fromClipId: 'c', id: 'x', lengthBeats: 0, toClipId: 'd', type: 'cut' }],
    queue: [{ clipId: 'c', fileName: 'a.mp3', fixed: true, id: 'q', mediaId: 'm' }],
  }
  const { subscribe, send, receive, notify } = setup()
  send.mockResolvedValue(JSON.stringify({ ok: true, revision: 0, canUndo: false, canRedo: false, project: before }))
  subscribe()
  await tick()
  const [track] = before.tracks, [bus] = before.buses
  const first = notify.mock.lastCall?.[0].project
  receive(JSON.stringify(event(1, 'A', {
    removed: [], tempo: before.tempo, masterVolumeDb: 0, media: [{ index: 0, item: before.media[0] }],
    tracks: [{ index: 0, item: { id: 't', name: 'A', mixer } }], buses: [{ index: 0, item: { id: 'b', name: bus.name, mixer } }],
    effects: [{ targetId: 't', index: 0, item: track.effects[0] }],
    clips: [{ trackId: 't', index: 0, item: track.clips[0] }],
    curves: [{ targetId: 't', ...track.automation![0] }],
    transitions: [{ index: 0, item: before.transitions![0] }],
    queue: [{ index: 0, item: before.queue![0] }],
  })))
  expect(notify).toHaveBeenCalledTimes(2)
  expect(notify.mock.lastCall?.[0].project).toBe(first)
})

it('has a list of transitions only while there is one, like a reading', async () => {
  const before = project(0)
  const first: Transition = { id: 'x', type: 'bassSwap', fromClipId: 'c', toClipId: 'd', lengthBeats: 16 }
  const second: Transition = { id: 'y', type: 'cut', fromClipId: 'd', toClipId: 'e', lengthBeats: 0 }
  const longer: Transition = { ...first, lengthBeats: 32 }
  const client = await follow(before)
  client.hear(nothing, before)
  client.hear({ ...nothing, transitions: [{ index: 0, item: first }] }, { ...before, transitions: [first] })
  client.hear({ ...nothing, transitions: [{ index: 1, item: second }] }, { ...before, transitions: [first, second] })
  client.hear({ ...nothing, transitions: [{ index: 0, item: longer }] }, { ...before, transitions: [longer, second] })
  client.hear(nothing, { ...before, transitions: [longer, second] })
  client.hear({ ...nothing, removed: ['x'] }, { ...before, transitions: [second] })
  client.hear({ ...nothing, removed: ['y'] }, before)
})

it('follows the queue without reading the project again', async () => {
  const before = project(0)
  const [a, b, c]: QueueEntry[] = ['a', 'b', 'c'].map(id => ({ id, fileName: id + '.mp3', fixed: false }))
  const read: QueueEntry = { ...a, mediaId: 'm', clipId: 'clip' }, moved: QueueEntry = { ...c, fixed: true }
  const client = await follow(before)
  client.hear({ ...nothing, queueShuffle: true }, { ...before, queueShuffle: true })
  client.hear({ ...nothing, queueShuffle: false }, before)
  client.hear({ ...nothing, queue: [{ index: 0, item: a }] }, { ...before, queue: [a] })
  client.hear({ ...nothing, queue: [{ index: 1, item: b }, { index: 2, item: c }] }, { ...before, queue: [a, b, c] })
  client.hear({ ...nothing, queue: [{ index: 0, item: read }] }, { ...before, queue: [read, b, c] })
  client.hear({ ...nothing, queue: [{ index: 1, item: moved }] }, { ...before, queue: [read, moved, b] })
  client.hear({ ...nothing, removed: ['clip', 'a'] }, { ...before, queue: [moved, b] })
  // As in a reading, an empty queue is left out.
  client.hear({ ...nothing, removed: ['b', 'c'] }, before)
})

// Describes an edit as contract/README.md says, by comparing the project on both sides of it.
function describe(before: ProjectSnapshot, after: ProjectSnapshot): ProjectChanges {
  const same = (a: unknown, b: unknown) => JSON.stringify(a) === JSON.stringify(b)
  const removed: string[] = []
  function compare<T extends { id: string }>(old: T[], now: T[]) {
    removed.push(...old.map(({ id }) => id).filter(id => !now.some(item => item.id === id)))
    let last = -1
    return now.flatMap((item, index) => {
      const from = old.findIndex(({ id }) => id === item.id)
      const kept = from > last && same(old[from], item)
      if (kept) last = from
      return kept ? [] : [{ index, item }]
    })
  }
  type Channel = { id: string, effects: Effect[], clips?: Clip[], automation?: ProjectSnapshot['master']['automation'] }
  const channels = (p: ProjectSnapshot): Channel[] => [...p.tracks, ...p.buses, { ...p.master, id: 'master' }]
  const pairs = channels(after).map(now =>
    ({ now, id: now.id, old: channels(before).find(({ id }) => id === now.id) ?? { id: now.id, effects: [] } as Channel }))
  const head = ({ id, name, mixer }: { id: string, name: string, mixer: Mixer }) => ({ id, name, mixer })
  const changes: ProjectChanges = {
    removed,
    media: compare(before.media, after.media),
    tracks: compare(before.tracks.map(head), after.tracks.map(head)),
    buses: compare(before.buses.map(head), after.buses.map(head)),
    effects: pairs.flatMap(({ id, old, now }) => compare(old.effects, now.effects).map(e => ({ targetId: id, ...e }))),
    clips: pairs.flatMap(({ id, old, now }) => compare(old.clips ?? [], now.clips ?? []).map(c => ({ trackId: id, ...c }))),
    curves: pairs.flatMap(({ id, old, now }) => {
      const params = new Set([...old.automation ?? [], ...now.automation ?? []].map(({ param }) => param))
      return [...params].map(param => {
        const points = (channel: Channel) => channel.automation?.find(curve => curve.param === param)?.points ?? []
        return { targetId: id, param, points: points(now), changed: !same(points(old), points(now)) }
      }).filter(({ changed }) => changed).map(({ changed: _, ...curve }) => curve)
    }),
    transitions: compare(before.transitions ?? [], after.transitions ?? []),
    queue: compare(before.queue ?? [], after.queue ?? []),
    // A new list of the event stops compiling here. The random edits below have to cover it too.
  } satisfies Record<Exclude<keyof ProjectChanges, 'tempo' | 'masterVolumeDb' | 'queueShuffle'>, unknown>
  const present = new Set(changes.clips.map(({ item }) => item.id))
  changes.removed = removed.filter(id => !present.has(id))
  if (!same(before.tempo, after.tempo)) changes.tempo = after.tempo
  if (before.queueShuffle !== after.queueShuffle) changes.queueShuffle = after.queueShuffle ?? false
  if (before.master.volumeDb !== after.master.volumeDb) changes.masterVolumeDb = after.master.volumeDb
  return changes
}

// A linear congruential generator. Math.random cannot repeat a failure.
function random(state: number) {
  return (count: number) => {
    state = (state * 48271) % 2147483647
    return state % count
  }
}

// The project before and after each of many edits, groups, undos and redos.
function* randomHistory(seed: number, steps: number): Generator<[ProjectSnapshot, ProjectSnapshot]> {
  const below = random(seed)
  let ids = 0
  const id = () => 'id' + ++ids
  const at = <T>(list: T[]): T | undefined => list[below(list.length || 1)]
  const insert = <T>(list: T[], item: T) => { list.splice(below(list.length + 1), 0, item) }
  const take = <T>(list: T[]) => list.splice(below(list.length || 1), 1)
  const shuffle = <T>(list: T[]) => { take(list).forEach(item => insert(list, item)) }

  function edit(p: ProjectSnapshot) {
    const track = at(p.tracks), bus = at(p.buses), channel = at([...p.tracks, ...p.buses])
    const owner = at([p.master, ...p.tracks, ...p.buses])!, automated = at([p.master, ...p.tracks])!
    const clip = track && at(track.clips), effect = at(owner.effects)
    const clips = p.tracks.flatMap(track => track.clips), from = at(clips), to = at(clips)
    const transitions = p.transitions ?? [], transition = at(transitions)
    const queue = p.queue ?? [], entry = at(queue)
    const edits = [
      () => insert(p.tracks, { id: id(), name: 'Faixa', mixer, effects: [], clips: [] }),
      () => insert(p.buses, { id: id(), name: 'Grupo', mixer, effects: [] }),
      () => insert(p.media, { id: id(), path: 'a.wav', hash: '', durationSamples: 480000 }),
      () => { if (below(3) === 0) take<unknown>(at<unknown[]>([p.tracks, p.buses, p.media])!) },
      () => shuffle(p.tracks),
      () => { if (channel) channel.name = 'Nome ' + below(9) },
      () => { if (channel) channel.mixer = { ...channel.mixer, volumeDb: 0 - below(60) } },
      () => { if (track && bus) track.mixer = { ...track.mixer, output: bus.id } },
      () => { p.master.volumeDb = 0 - below(60) },
      () => { p.tempo = { bpm: 60 + below(90), timeSignature: [3 + below(2), 4] } },
      () => insert(owner.effects, { id: id(), type: 'eq3', params: { lowGainDb: 0 } }),
      () => take(owner.effects),
      () => shuffle(owner.effects),
      () => { if (effect) effect.params = { lowGainDb: 0 - below(40) } },
      () => {
        const param = at(['a.lowGainDb', 'b.lowGainDb', 'volumeDb'])!
        const others = (automated.automation ?? []).filter(curve => curve.param !== param)
        if (below(2)) others.push({ param, points: [[0, 0], [1 + below(8), 0 - below(40)]] })
        if (others.length) automated.automation = others.sort((a, b) => a.param < b.param ? -1 : 1)
        else delete automated.automation
      },
      () => { if (clip) clip.startBeat = below(64) },
      () => { if (clip) { if (clip.stretch) delete clip.stretch; else clip.stretch = { speed: 1.25 } } },
      () => { if (track) take(track.clips) },
      () => { if (track) take(track.clips).forEach(moved => insert(at(p.tracks)!.clips, moved)) },
      () => { if (from && to && from !== to) insert(transitions,
        { id: id(), type: 'crossfade', fromClipId: from.id, toClipId: to.id, lengthBeats: 1 + below(16) }) },
      () => { if (transition) transition.lengthBeats = 1 + below(16) },
      () => take(transitions),
      () => { queue.push({ id: id(), fileName: 'a.mp3', fixed: false }) },
      () => { shuffle(queue); if (entry) entry.fixed = below(2) === 0 },
      () => { if (entry && clip && !queue.some(({ clipId }) => clipId === clip.id))
        Object.assign(entry, { mediaId: clip.mediaId, clipId: clip.id }) },
      () => take(queue),
    ]
    const create = () => { if (track) insert(track.clips, { id: id(), mediaId: 'm', startBeat: below(64),
      sourceOffsetSamples: 0, lengthSamples: 96000, fadeInBeats: 0, fadeOutBeats: 0 }) }
    ;(edits[below(edits.length + 4)] ?? create)()
    // As in the engine, a transition leaves with either of its clips, a song of the queue leaves with its clip, and an
    // empty list is left out.
    const present = new Set(p.tracks.flatMap(track => track.clips.map(({ id }) => id)))
    const left = transitions.filter(({ fromClipId, toClipId }) => present.has(fromClipId) && present.has(toClipId))
    if (left.length) p.transitions = left
    else delete p.transitions
    const songs = queue.filter(({ clipId }) => clipId === undefined || present.has(clipId))
    if (songs.length) p.queue = songs
    else delete p.queue
  }

  const history = [project(0)]
  let cursor = 0
  for (let step = 0; step < steps; step++) {
    const before = history[cursor]
    const kind = below(10)
    if (kind < 2 && cursor > 0) cursor--
    else if (kind === 2 && cursor + 1 < history.length) cursor++
    else {
      const after = structuredClone(before)
      for (let left = kind === 3 ? 6 : 1; left > 0; left--) edit(after)
      history.splice(++cursor, Infinity, after)
    }
    yield [before, history[cursor]]
  }
  // From the end to the beginning at once, as when a large group is undone.
  yield [history[cursor], history[0]]
}

it.each([1, 2, 3])('assembles the same project from the events of random edits, seed %i', async seed => {
  const client = await follow(project(0))
  for (const [before, after] of randomHistory(seed, 300)) client.hear(describe(before, after), after)
})

it.each([4, 5])('reaches the same project after lost events and reloaded pages, seed %i', async seed => {
  const { send, receive, subscribe, notify, onError } = setup()
  let revision = 0, current = project(0)
  send.mockImplementation(async () =>
    JSON.stringify({ ok: true, revision, canUndo: true, canRedo: true, project: current }))
  let close = subscribe()
  await tick()
  const below = random(seed)
  const times = { lost: 0, reloaded: 0, applied: 0 }
  for (const [before, after] of randomHistory(seed, 150)) {
    current = after
    revision++
    const kind = below(6)
    if (kind === 0) {
      times.lost++
      continue
    }
    const reads = send.mock.calls.length
    if (kind === 1) {
      times.reloaded++
      close()
      close = subscribe()
    } else receive(JSON.stringify(event(revision, 'A', describe(before, after))))
    if (send.mock.calls.length > reads) await tick()
    else times.applied++
    expect(notify.mock.lastCall?.[0].revision).toBe(revision)
    expect(notify.mock.lastCall?.[0].project).toStrictEqual(after)
  }
  expect(onError).not.toHaveBeenCalled()
  for (const count of Object.values(times)) expect(count).toBeGreaterThan(10)
})
