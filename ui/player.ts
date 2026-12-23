import { arrange, slots, timing, track, type Slot } from './arrangement'
import { errorMessage, newId, type createClient } from './commands'
import type { Job, ProjectSnapshot, Response, TransportStatus } from './contract.generated'

type Memory = {
  projectId: string
  starting?: { slot: Slot, name: string, known: string[] }
  pending: Partial<Record<Slot, { id: string, name: string }>>
  files: Record<string, { name: string, warning: string }>
}
type PlayerState = {
  project?: ProjectSnapshot
  transport?: TransportStatus
  // Where the person is moving the position bar to, until the engine gets there.
  wanted?: number
  imports: Partial<Record<Slot, Job>>
  files: Memory['files']
  picking?: Slot
  listed?: boolean
  busy?: boolean
  error?: string
  soundError?: string
}

function checked(response: Response) {
  if (!response.ok) throw new Error(errorMessage(response.error.code))
  return response
}
const layout = (p?: ProjectSnapshot) => JSON.stringify(p && [p.tempo, slots.map(slot => track(p, slot)?.clips)])
const message = (e: unknown) => e instanceof Error ? e.message : errorMessage('InternalError')

export function createPlayer(client: ReturnType<typeof createClient>) {
  let state: PlayerState = { imports: {}, files: {} }
  let active = false, reading = false
  let revision = -1, generation = 0, timer = 0, seekTimer = 0
  let memory: Memory
  let jobs: Job[] = []
  let notify = () => {}
  function update(change: Partial<PlayerState>) {
    state = { ...state, ...change }
    if (active) notify()
  }
  const report = (e: unknown) => update({ error: message(e) })
  const save = () => history.replaceState({ ...history.state, player: memory }, '')

  function schedule(ms = 0) {
    clearTimeout(timer)
    if (active && document.visibilityState === 'visible') timer = globalThis.setTimeout(poll, ms)
  }
  async function poll() {
    if (reading || !active || document.visibilityState !== 'visible') return
    const token = generation
    reading = true
    try {
      const response = await client.readTransport()
      if (!active || token !== generation || state.busy) return
      const transport = checked(response).transport!
      update({ transport, soundError: undefined })
      const p = state.project
      if (p && transport.state === 'playing' && state.wanted === undefined && track(p, 'first') && track(p, 'second') &&
          transport.sample >= timing(p).end) {
        // The reported cursor points ahead of the audio already heard.
        setTimeout(() => {
          if (active && token === generation && state.project === p) void control('stop', true)
        }, 80)
        return
      }
    } catch (e) {
      if (token === generation) update({ soundError: message(e), transport: undefined })
    } finally {
      reading = false
      if (slots.some(slot => state.imports[slot]?.state === 'done')) reconcile()
      schedule(state.transport?.state === 'playing' ? 50 : 750)
    }
  }

  // A jump per movement would chop the music, so wait until the bar rests.
  function seek(sample: number) {
    ++generation
    update({ wanted: sample })
    clearTimeout(seekTimer)
    if (active) seekTimer = globalThis.setTimeout(() => {
      if (state.wanted === undefined) return
      if (state.busy) seek(state.wanted)
      else void control('seek', true)
    }, 150)
  }

  // Automatic commands keep a warning on screen; only a person's click clears it.
  async function control(action: 'play' | 'pause' | 'stop' | 'preview' | 'seek', automatic = false) {
    if (state.busy) return
    ++generation
    const { wanted } = state
    if (action !== 'pause') clearTimeout(seekTimer)
    update(automatic ? { busy: true } : { busy: true, error: undefined })
    try {
      let target = action === 'preview' ? timing(state.project!).preview
        : action === 'play' || action === 'seek' ? wanted : undefined
      // An undo can leave the position after the end, where there is nothing to hear.
      if (action === 'play' && (target ?? state.transport?.sample ?? 0) >= timing(state.project!).end) target = 0
      let transport = target === undefined ? state.transport : checked(await client.seek(target)).transport
      // The arrangement may shrink while the seek above is on its way.
      if (action === 'play' && target !== undefined && target !== 0 && target >= timing(state.project!).end) {
        transport = checked(await client.seek(0)).transport
      }
      if (action !== 'seek') transport = checked(await client[action === 'preview' ? 'play' : action]()).transport
      update({ transport })
    } catch (e) { report(e) }
    finally {
      // Keep a newer movement. Its own timer will send it.
      const settled = action !== 'pause' && state.wanted === wanted
      update({ busy: false, wanted: settled ? undefined : state.wanted })
      schedule(50)
      reconcile()
    }
  }

  function snapshot(p: ProjectSnapshot, version: number) {
    if (!active || version <= revision) return
    if (!memory) {
      const saved = history.state?.player
      memory = saved?.projectId === p.id ? saved : { projectId: p.id, pending: {}, files: {} }
    }
    revision = version
    // A point chosen on the previous arrangement means nothing in this one.
    if (layout(p) !== layout(state.project)) {
      clearTimeout(seekTimer)
      update({ wanted: undefined })
    }
    update({ project: p, files: memory.files })
    reconcile()
  }
  async function read() {
    const response = checked(await client.read())
    snapshot(response.project!, response.revision)
  }

  // Job and project revisions are independent. Wait for both, then serialize groups.
  function reconcile() {
    if (!active || !memory || state.busy || !state.listed) return
    // Only one picker can start a job. Its reply can be lost on reload.
    if (memory.starting && !state.picking) {
      const { slot, name, known } = memory.starting
      const started = jobs.find(j => j.kind === 'import_media' && !known.includes(j.id))
      if (started) memory.pending[slot] = { id: started.id, name }
      delete memory.starting
      save()
    }
    const imports: PlayerState['imports'] = {}
    for (const slot of slots) {
      const pending = memory.pending[slot]
      if (!pending) continue
      const job = jobs.find(j => j.id === pending.id)
      if (job?.state === 'failed' || job?.state === 'cancelled') {
        delete memory.pending[slot]
        save()
        if (job.error) update({ error: errorMessage(job.error.code) })
        continue
      }
      imports[slot] = job ?? { id: pending.id, kind: 'import_media', state: 'queued', revision: 0, cancellable: true }
    }
    update({ imports })
    if (!state.transport && !state.soundError) return
    for (const slot of slots) {
      const job = imports[slot]
      if (job?.state !== 'done' || job.result?.kind !== 'import_media') continue
      const { mediaId, warning } = job.result
      if (state.project?.media.some(m => m.id === mediaId)) {
        void mount(slot, mediaId, warning)
        break
      }
    }
  }

  async function mount(slot: Slot, mediaId: string, warning: string) {
    clearTimeout(seekTimer)
    update({ busy: true, wanted: undefined })
    try {
      const name = memory.pending[slot]!.name
      memory.files = { ...memory.files, [mediaId]: { name, warning } }
      save()
      if (track(state.project!, slot)?.clips[0]?.mediaId !== mediaId) {
        // Stopped is not enough: the bar can leave a stopped position past the end of the new arrangement.
        if (state.transport && (state.transport.state !== 'stopped' || state.transport.sample)) {
          ++generation
          update({ transport: checked(await client.stop()).transport })
        }
        if (!active) return
        const commands = arrange(state.project!, slot, mediaId, newId)
        checked(await client.group('Montar passagem', commands))
        await read()
      }
    } catch (e) { report(e) }
    finally {
      if (active) {
        delete memory.pending[slot]
        save()
        update({ busy: false, files: memory.files })
        reconcile()
      }
    }
  }

  async function choose(slot: Slot) {
    if (!memory || !state.listed || state.picking || memory.pending[slot]) return
    update({ picking: slot, error: undefined })
    try {
      const { path } = checked(await client.chooseMediaFile())
      if (!path || !active) return
      const name = path.split(/[\\/]/).pop()!
      const known = [...jobs.map(j => j.id), ...Object.values(memory.pending).map(j => j.id)]
      memory.starting = { slot, name, known }
      save()
      const { jobId } = checked(await client.startJob({ kind: 'import_media', path }))
      if (active) memory.pending[slot] = { id: jobId!, name }
    } catch (e) { report(e) }
    finally {
      if (active) {
        delete memory.starting
        save()
        update({ picking: undefined })
        reconcile()
      }
    }
  }
  async function cancel(slot: Slot) {
    try { checked(await client.cancelJob(memory.pending[slot]!.id)) }
    catch (e) { report(e) }
  }

  function subscribe(listener: () => void) {
    active = true
    notify = listener
    const stop = client.subscribe(event => {
      if (event.project) snapshot(event.project, event.revision)
      else void read().catch(report)
    }, report)
    const stopJobs = client.subscribeJobs(list => { jobs = list; update({ listed: true }); reconcile() }, report)
    const visible = () => schedule()
    document.addEventListener('visibilitychange', visible)
    schedule()
    return () => {
      active = false
      stop()
      stopJobs()
      clearTimeout(timer)
      clearTimeout(seekTimer)
      document.removeEventListener('visibilitychange', visible)
    }
  }
  return { subscribe, snapshot: () => state, choose, cancel, control, seek }
}
