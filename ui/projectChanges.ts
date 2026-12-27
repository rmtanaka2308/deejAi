import type {
  AutomationCurve, Bus, ChangedChannel, Channel, Clip, Effect, ProjectChanges, ProjectSnapshot, Track,
} from './contract.generated'

type Contents = { effects: Effect[], clips?: Clip[], automation?: AutomationCurve[] }

/** The old value, if the new one says the same. The engine always writes the fields in the same order. */
function keep<T>(old: T | undefined, next: T): T {
  return old !== undefined && JSON.stringify(old) === JSON.stringify(next) ? old : next
}

/** The old object or list, if the new one holds exactly the same objects. */
function share<T extends object>(old: T, next: T): T {
  const keys = Object.keys(next) as (keyof T)[]
  return keys.length === Object.keys(old).length && keys.every(key => old[key] === next[key]) ? old : next
}

/**
 * The project after an event, as contract/README.md describes. `project` stays as it is, and everything that did not
 * change is the same object in both. Throws if the changes do not fit the project.
 */
export function applyChanges(project: ProjectSnapshot, changes: ProjectChanges): ProjectSnapshot {
  const {
    removed: removedIds, tempo, queueShuffle, masterVolumeDb, media, tracks, buses, effects, clips, curves, transitions, queue,
    ...unknown
  } = changes
  // A new field of the event stops compiling here, and would otherwise be ignored without a word. Name it above and
  // apply it below: a list of the project goes through `place`, like `media`, and its ids into `taken`.
  unknown satisfies Record<string, never>

  const removed = new Set(removedIds)
  const taken = new Set(removed)
  for (const list of [media, tracks, buses, effects, clips, transitions, queue])
    for (const { item } of list) taken.add(item.id)

  function place<T extends { id: string }, Arrival extends { id: string }>(
    items: T[], arrivals: { index: number, item: Arrival }[], settle: (old: T | undefined, item: Arrival) => T,
  ): T[] {
    const next = items.filter(({ id }) => !taken.has(id))
    if (next.length === items.length && !arrivals.length) return items
    for (const { index, item } of arrivals) {
      if (index > next.length) throw new Error(`There is no place ${index} for ${item.id}`)
      next.splice(index, 0, settle(items.find(({ id }) => id === item.id), item))
    }
    return share(items, next)
  }

  function placeCurves(old: AutomationCurve[], owner: string) {
    const changed = curves.filter(({ targetId }) => targetId === owner)
    const next = old.filter(({ param }) => !changed.some(curve => curve.param === param))
    for (const { param, points } of changed)
      if (points.length) next.push(keep(old.find(curve => curve.param === param), { param, points }))
    return share(old, next.sort((a, b) => a.param < b.param ? -1 : 1))
  }

  function placeContents<T extends Contents>(channel: T, owner: string): T {
    const { automation = [], ...rest } = channel
    const next: Contents = {
      ...rest, effects: place(channel.effects, effects.filter(({ targetId }) => targetId === owner), keep),
    }
    if (channel.clips)
      next.clips = place(channel.clips, clips.filter(({ trackId }) => trackId === owner), keep)
    const placed = placeCurves(automation, owner)
    if (placed.length) next.automation = placed
    return share(channel, next as T)
  }

  function placeChannels<T extends Channel & Contents>(channels: T[], arrivals: ChangedChannel[], empty: Contents) {
    const next = place(channels, arrivals, (old, item) => {
      // Made again with the same id, it does not inherit what the old one had.
      const contents = old && !removed.has(item.id) ? old : empty
      const channel = { ...contents, ...item, mixer: keep(old?.mixer, item.mixer) } as T
      return old ? share(old, channel) : channel
    })
    return share(channels, next.map(channel => placeContents(channel, channel.id)))
  }

  const { transitions: oldTransitions = [], queue: oldQueue = [], ...rest } = project
  const next: ProjectSnapshot = {
    ...rest,
    tempo: keep(project.tempo, tempo ?? project.tempo),
    media: place(project.media, media, keep),
    tracks: placeChannels<Track>(project.tracks, tracks, { effects: [], clips: [] }),
    buses: placeChannels<Bus>(project.buses, buses, { effects: [] }),
    master: placeContents(project.master, 'master'),
  }
  // The engine leaves these lists out of the project while they are empty.
  const placedTransitions = place(oldTransitions, transitions, keep)
  if (placedTransitions.length) next.transitions = placedTransitions
  const placedQueue = place(oldQueue, queue, keep)
  if (placedQueue.length) next.queue = placedQueue
  if (queueShuffle === true) next.queueShuffle = true
  if (queueShuffle === false) delete next.queueShuffle
  if (masterVolumeDb !== undefined) next.master = share(next.master, { ...next.master, volumeDb: masterVolumeDb })

  const trackIds = new Set(next.tracks.map(({ id }) => id))
  const ownerIds = new Set(['master', ...trackIds, ...next.buses.map(({ id }) => id)])
  if (!clips.every(({ trackId }) => trackIds.has(trackId)) ||
      ![...effects, ...curves].every(({ targetId }) => ownerIds.has(targetId)))
    throw new Error('The changes are for a track or bus that is not in the project')
  return share(project, next)
}
