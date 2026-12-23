import type { ChangeEvent } from 'react'
import { renderToStaticMarkup } from 'react-dom/server'
import { afterEach, expect, it, vi } from 'vitest'
import { arrange, heardSamples, timing } from './arrangement'
import { createClient, newId } from './commands'
import type { Job, ProjectSnapshot, Request, TransportStatus } from './contract.generated'
import { createPlayer } from './player'
import { PlayerScreen, PositionSlider } from './PlayerScreen'

const rate = 44100
const media = (seconds: number) => ({
  id: newId(), path: 'media/' + newId() + '.wav', hash: 'hash', durationSamples: seconds * rate,
})

function project(first = 30, second = 20): ProjectSnapshot {
  const a = { ...media(first), title: 'Mar', artist: 'Trio' }
  const b = { ...media(second), title: 'Sol' }
  return {
    id: newId(), formatVersion: 1, name: 'Teste', sampleRate: rate, tempo: { bpm: 90, timeSignature: [4, 4] },
    master: { volumeDb: 0, effects: [] }, media: [a, b], buses: [],
    tracks: [a, b].map((song, i) => ({
      id: newId(), name: i ? 'Segunda música' : 'Primeira música', effects: [],
      mixer: { volumeDb: 0, pan: 0, mute: false, solo: false, output: 'master' },
      clips: [{ id: newId(), mediaId: song.id, lengthSamples: song.durationSamples, sourceOffsetSamples: 0,
        startBeat: i ? 33 : 0, fadeInBeats: i ? 12 : 0, fadeOutBeats: i ? 0 : 12 }],
    })),
  }
}

it.each([[30, 20, 33, 12], [2, 20, 1.5, 1.5], [30, 4, 42, 3]])(
  'places %is then %is at 90 BPM and 44100 Hz', (first, second, startBeat, fade) => {
    const p = project(first, second)
    p.tracks = []
    const [a, b] = p.media
    const commands = arrange(p, 'first', a.id, newId)
    const track = commands.find(c => c.kind === 'add_track')
    const clip = commands.find(c => c.kind === 'create_clip')
    expect(track).toBeDefined()
    expect(clip).toMatchObject({ trackId: track?.id, mediaId: a.id, startBeat: 0, lengthSamples: first * rate })
    p.tracks.push({ ...project().tracks[0], ...track!, clips: [clip!] })
    const group = arrange(p, 'second', b.id, newId)
    const next = group.find(c => c.kind === 'add_track')
    expect(next).toBeDefined()
    expect(group).toContainEqual({ kind: 'set_clip_fades', clipId: clip!.id, fadeInBeats: 0, fadeOutBeats: fade })
    expect(group.find(c => c.kind === 'create_clip')).toMatchObject({
      trackId: next?.id, mediaId: b.id, startBeat, lengthSamples: second * rate,
      sourceOffsetSamples: 0, fadeInBeats: fade, fadeOutBeats: 0,
    })
  })

it('ends a stretched clip where it stops being heard', () => {
  const p = project()
  const [first, second] = p.tracks.map(t => t.clips[0])
  const start = timing(p).end - second.lengthSamples
  second.stretch = { speed: 1.25 }
  expect(timing(p).end).toBe(start + second.lengthSamples / 1.25)
  // Heard from sample 1 (2 / 1.5) to sample 669 (1003 / 1.5).
  expect(heardSamples({ ...second, sourceOffsetSamples: 2, lengthSamples: 1001, stretch: { speed: 1.5 } })).toBe(668)
  // The first song lasts 24 s instead of 30, so the second one enters 8 s before that.
  first.stretch = { speed: 1.25 }
  expect(arrange(p, 'second', p.media[1].id, newId)).toContainEqual(
    expect.objectContaining({ kind: 'create_clip', startBeat: 24, fadeInBeats: 12 }))
})

afterEach(() => {
  vi.useRealTimers()
  vi.unstubAllGlobals()
})

const tick = (ms = 0) => vi.advanceTimersByTimeAsync(ms)

async function open(initial = project(), output: TransportStatus['output'] | 'failed' = 'ready') {
  vi.useFakeTimers()
  const doc = Object.assign(new EventTarget(), { visibilityState: 'visible' })
  vi.stubGlobal('document', doc)
  const history = { state: null as unknown, replaceState(value: unknown) { this.state = structuredClone(value) } }
  vi.stubGlobal('history', history)
  const requests: Request[] = []
  const listeners = new Map<string, (text: string) => void>()
  const job: Job = { id: newId(), revision: 1, kind: 'import_media', state: 'running', cancellable: true, progress: 0.4 }
  const engine = {
    project: initial, revision: 0, jobs: [] as Job[], path: 'C:/Músicas/Chuva.mp3',
    status: { state: 'stopped', sample: 0, sampleRate: rate, output: output === 'failed' ? 'unavailable' : output } as TransportStatus,
    delay: undefined as Promise<void> | undefined,
    seekDelay: undefined as Promise<void> | undefined,
    groupDelay: undefined as Promise<void> | undefined, rejectGroup: false,
    startDelay: undefined as Promise<void> | undefined,
  }
  const client = createClient({
    listen(event, receive) {
      listeners.set(event, receive)
      return () => { listeners.delete(event) }
    },
    async send(text) {
      const r: Request = JSON.parse(text)
      requests.push(r)
      const ok = (extra = {}) => JSON.stringify({ ok: true, revision: engine.revision, canUndo: false, canRedo: false, ...extra })
      switch (r.op) {
        case 'readProject': return ok({ project: engine.project })
        case 'listJobs': return ok({ jobs: engine.jobs, jobsRevision: job.revision })
        case 'chooseMediaFile': return ok(engine.path ? { path: engine.path } : { cancelled: true })
        case 'startJob': {
          const next = engine.jobs.length ? { ...job, id: newId(), revision: 2 } : job
          engine.jobs.push(next)
          await engine.startDelay
          return ok({ jobId: next.id })
        }
        case 'executeGroup':
          await engine.groupDelay
          if (engine.rejectGroup) return ok({ ok: false, error: { code: 'InternalError' } })
          return ok()
        case 'readTransport': {
          if (output === 'failed') return ok({ ok: false, error: { code: 'AudioEngineUnavailable', path: 'op', message: '' } })
          const response = ok({ transport: engine.status })
          await engine.delay
          return response
        }
        case 'play': engine.status.state = 'playing'; break
        case 'pause': engine.status.state = 'paused'; break
        case 'stop': engine.status.state = 'stopped'; engine.status.sample = 0; break
        case 'seek': engine.status.sample = r.sample; await engine.seekDelay; break
        default: return ok()
      }
      return ok({ transport: engine.status })
    },
  })
  let player = createPlayer(client)
  let dispose = player.subscribe(() => {})
  await tick()
  return {
    engine, job, doc, requests, get player() { return player },
    page: () => renderToStaticMarkup(<PlayerScreen player={player} />),
    edits: () => requests.filter(r => r.op === 'executeGroup' || r.op === 'execute'),
    async reload() {
      dispose()
      player = createPlayer(client)
      dispose = player.subscribe(() => {})
      await tick()
    },
    async change(p: ProjectSnapshot) {
      engine.project = p
      listeners.get('projectChanged')?.(JSON.stringify({ projectId: p.id, revision: ++engine.revision,
        canUndo: true, canRedo: false, affectedIds: [] }))
      await tick()
    },
    async emit(update: Partial<Job>) {
      const event = { ...job, ...update }
      engine.jobs = engine.jobs.map(j => j.id === event.id && j.revision < event.revision ? event : j)
      listeners.get('jobChanged')?.(JSON.stringify(event))
      await tick()
    },
  }
}

const disabled = /<button[^>]*disabled[^>]*>Tocar<\/button>/

it('opens without edits, explains missing songs and leaves picker cancellation silent', async () => {
  const app = await open({ ...project(), media: [], tracks: [] })
  app.engine.path = ''
  await app.player.choose('first')
  expect(app.requests.map(r => r.op)).toContain('chooseMediaFile')
  expect(app.requests.map(r => r.op)).not.toContain('startJob')
  expect(app.edits()).toEqual([])
  const page = app.page()
  for (const text of ['Primeira música', 'Segunda música', 'Escolha duas músicas', 'batida', 'ainda'])
    expect(page).toContain(text)
  for (const label of ['Escolher a primeira música', 'Escolher a segunda música'])
    expect(page).toContain(label)
  expect(page).toMatch(disabled)
  expect(page).not.toContain('role="alert"')
})

it('shows different advice for a missing engine and a missing device', async () => {
  const failed = (await open(project(), 'failed')).page()
  expect(failed).toContain('O motor de som não abriu')
  expect(failed).not.toContain('Conecte')
  expect(failed).toMatch(disabled)
  const missing = (await open(project(), 'unavailable')).page()
  expect(missing).toContain('Nenhuma saída de som')
  expect(missing).toMatch(disabled)
})

it('previews three seconds before the overlap and follows pause, resume, stop and the end', async () => {
  const { player, requests, page, engine } = await open()
  await player.control('preview')
  expect(requests.slice(-2)).toEqual([{ op: 'seek', sample: 19 * rate }, { op: 'play' }])
  expect(page()).toMatch(disabled)
  for (const label of ['Pausar', 'Parar', 'Ouvir a passagem'])
    expect(page()).toContain('>' + label + '</button>')
  expect(page()).toContain('0:19')
  expect(page()).toContain('0:42')
  await player.control('pause')
  expect(page()).toMatch(/<button(?![^>]*disabled)[^>]*>Tocar<\/button>/)
  for (const op of ['play', 'stop', 'play'] as const) await player.control(op)
  expect(requests.slice(-4).map(r => r.op)).toEqual(['pause', 'play', 'stop', 'play'])
  engine.status.sample = 42 * rate
  await tick(200)
  expect(engine.status.state).toBe('stopped')
  expect(page()).toContain('0:00')
})

it('limits visible polling, never overlaps reads and ignores a stale playing reply after pause', async () => {
  const { requests, player, doc, engine } = await open()
  const count = () => requests.filter(r => r.op === 'readTransport').length
  await player.control('play')
  await tick(1000)
  expect(count()).toBeGreaterThan(1)
  expect(count()).toBeLessThanOrEqual(32)
  const before = count()
  let release!: () => void
  engine.delay = new Promise(resolve => { release = resolve })
  await tick(1000)
  expect(count()).toBe(before + 1)
  await player.control('pause')
  doc.visibilityState = 'hidden'
  doc.dispatchEvent(new Event('visibilitychange'))
  release()
  await tick(2000)
  expect(count()).toBe(before + 1)
  expect(player.snapshot().transport?.state).toBe('paused')
})

it.each(['failed', 'cancelled'] as const)('keeps both songs when a replacement is %s', async state => {
  const app = await open()
  await app.player.choose('first')
  await app.emit({})
  if (state === 'cancelled') {
    await app.player.cancel('first')
    expect(app.requests).toContainEqual({ op: 'cancelJob', jobId: app.job.id })
  }
  await app.emit({ state, revision: 2, cancellable: false, error: state === 'failed'
    ? { code: 'MediaUnreadable', path: 'job.path', message: 'Não foi possível ler o áudio.' } : undefined })
  expect(app.edits()).toEqual([])
  const page = app.page()
  for (const text of ['Mar', 'Trio', 'Sol']) expect(page).toContain(text)
  if (state === 'failed') {
    expect(page).toContain('role="alert"')
    expect(page).toContain('Não foi possível ler o áudio')
  } else expect(page).not.toContain('role="alert"')
})

it('recovers an import after reload, waits for its media, groups once and follows undo and redo', async () => {
  const app = await open()
  await app.player.control('play')
  await app.player.choose('second')
  expect(app.requests).toContainEqual({ op: 'startJob', job: { kind: 'import_media', path: app.engine.path } })
  await app.reload()
  expect(app.page()).toContain('40%')
  expect(app.page()).toContain('Cancelar')
  expect(app.player.snapshot().imports.second?.id).toBe(app.job.id)
  const song = media(24)
  const warning = 'Alguns trechos podem estar em silêncio.'
  await app.emit({ revision: 3, state: 'done', cancellable: false,
    result: { kind: 'import_media', mediaId: song.id, warning } })
  await app.emit({ revision: 2, progress: 0.6 })
  expect(app.edits()).toEqual([])
  expect(app.engine.status.state).toBe('playing')
  const p = app.engine.project
  const imported = { ...p, media: [...p.media, song] }
  await app.change(imported)
  expect(app.edits()).toHaveLength(1)
  const [group] = app.edits()
  expect(group).toMatchObject({ op: 'executeGroup', commands: expect.arrayContaining([
    { kind: 'delete_clip', clipId: p.tracks[1].clips[0].id },
    expect.objectContaining({ kind: 'create_clip', mediaId: song.id, trackId: p.tracks[1].id }),
  ]) })
  expect(app.requests.findIndex(r => r.op === 'stop')).toBeGreaterThan(-1)
  expect(app.requests.findIndex(r => r.op === 'stop')).toBeLessThan(app.requests.indexOf(group))
  const replaced = structuredClone(imported)
  Object.assign(replaced.tracks[1].clips[0], { id: newId(), mediaId: song.id, lengthSamples: song.durationSamples })
  await app.change(replaced)
  expect(app.page()).toContain(warning)
  expect(app.page()).toMatch(/role="(status|alert)"/)
  await app.change(imported)
  await app.reload()
  expect(app.page()).toContain('Sol')
  await app.change(replaced)
  await app.reload()
  expect(app.page()).toContain('Chuva.mp3')
  expect(app.page()).not.toContain('C:/')
  expect(app.edits()).toHaveLength(1)
})

const done = (id: string, mediaId: string): Job => ({
  id, revision: 3, kind: 'import_media', state: 'done', cancellable: false,
  result: { kind: 'import_media', mediaId, warning: '' },
})

it('recovers the slot when the page reloads before startJob answers', async () => {
  const app = await open()
  let release!: () => void
  app.engine.startDelay = new Promise(resolve => { release = resolve })
  const choosing = app.player.choose('second')
  await tick()
  await app.reload()
  expect(app.player.snapshot().imports.second?.id).toBe(app.job.id)
  release()
  await choosing
  expect(app.requests.filter(r => r.op === 'startJob')).toHaveLength(1)
})

it.each([true, false])('serializes both groups when second finishes first (picked first: %s)', async secondFirst => {
  const p = project()
  const app = await open({ ...p, tracks: [], media: [] })
  await app.player.choose(secondFirst ? 'second' : 'first')
  await app.player.choose(secondFirst ? 'first' : 'second')
  expect(app.engine.jobs).toHaveLength(2)
  await app.change({ ...p, tracks: [] })
  let release!: () => void
  app.engine.groupDelay = new Promise(resolve => { release = resolve })
  await app.emit(done(app.engine.jobs[secondFirst ? 0 : 1].id, p.media[1].id))
  await app.emit(done(app.engine.jobs[secondFirst ? 1 : 0].id, p.media[0].id))
  expect(app.edits()).toHaveLength(1)
  const group = app.edits()[0]
  if (group.op !== 'executeGroup') throw new Error('Expected group')
  const track = group.commands.find(c => c.kind === 'add_track')!
  const clip = group.commands.find(c => c.kind === 'create_clip')!
  expect(clip.mediaId).toBe(p.media[1].id)
  await app.change({ ...p, tracks: [{ ...p.tracks[1], ...track, clips: [clip] }] })
  expect(app.page().indexOf('Sol')).toBeGreaterThan(app.page().indexOf('Segunda música'))
  expect(app.edits()).toHaveLength(1)
  release()
  await tick()
  expect(app.edits()).toHaveLength(2)
  expect(app.edits()[1]).toMatchObject({ commands: expect.arrayContaining([
    expect.objectContaining({ kind: 'create_clip', mediaId: p.media[0].id, startBeat: 0, fadeOutBeats: 12 }),
    expect.objectContaining({ kind: 'move_clip', clipId: clip.id, startBeat: 33 }),
    expect.objectContaining({ kind: 'set_clip_fades', clipId: clip.id, fadeInBeats: 12 }),
  ]) })
})

it('recovers a finished job once and leaves the old arrangement intact after rejection', async () => {
  const app = await open()
  await app.player.control('play')
  await app.player.choose('second')
  const song = media(20)
  app.engine.project.media.push(song)
  app.engine.jobs = [done(app.job.id, song.id)]
  app.engine.rejectGroup = true
  await app.reload()
  expect(app.engine.status.state).toBe('stopped')
  expect(app.edits()).toHaveLength(1)
  expect(app.page()).toContain('role="alert"')
  expect(app.page()).toContain('Sol')
  expect(app.page()).not.toContain('Importando')
  await app.reload()
  await tick(2000)
  expect(app.edits()).toHaveLength(1)
})

const bar = (page: string) => page.match(/<input[^>]*type="range"[^>]*>/)?.[0] ?? ''

it('shows a position bar that jumps once the person stops moving it', async () => {
  const { player, page, requests, engine } = await open()
  expect(bar(page())).toContain('aria-label="Posição da música"')
  expect(bar(page())).toContain('max="42"')
  await player.control('play')
  const seeks = () => requests.filter(r => r.op === 'seek')
  for (const second of [5, 12, 25]) {
    player.seek(second * rate)
    // The bar and the clock follow the hand, not the music that is still playing.
    expect(bar(page())).toContain('value="' + second + '"')
    await tick(60)
  }
  expect(page()).toContain('0:25 / 0:42')
  expect(bar(page())).toContain('aria-valuetext="0:25 de 0:42"')
  expect(seeks()).toEqual([])
  await tick(150)
  expect(seeks()).toEqual([{ op: 'seek', sample: 25 * rate }])
  expect(engine.status.state).toBe('playing')
  engine.status.sample = 27 * rate
  await tick(200)
  expect(bar(page())).toContain('value="27"')
})

it('plays from the chosen point and lets stop and the end win over a pending jump', async () => {
  const { player, page, requests, engine } = await open()
  player.seek(10 * rate)
  await player.control('play')
  expect(requests.slice(-2)).toEqual([{ op: 'seek', sample: 10 * rate }, { op: 'play' }])
  player.seek(20 * rate)
  await player.control('stop')
  await tick(1000)
  expect(requests.filter(r => r.op === 'seek')).toHaveLength(1)
  expect(bar(page())).toContain('value="0"')

  await player.control('play')
  engine.status.sample = 42 * rate
  await tick(60)
  // Grabbing the bar just as the music ends must not be undone by the automatic stop.
  player.seek(15 * rate)
  await tick(400)
  expect(engine.status).toMatchObject({ state: 'playing', sample: 15 * rate })
})

it('starts a new arrangement from the beginning, even when the old position was stopped', async () => {
  const app = await open()
  app.player.seek(40 * rate)
  await tick(200)
  expect(app.engine.status).toMatchObject({ state: 'stopped', sample: 40 * rate })
  await app.player.choose('second')
  const song = media(4)
  await app.change({ ...app.engine.project, media: [...app.engine.project.media, song] })
  await app.emit(done(app.job.id, song.id))
  expect(app.edits()).toHaveLength(1)
  expect(app.engine.status.sample).toBe(0)
})

it('plays from the beginning when an undo left the position after the end', async () => {
  const app = await open()
  app.player.seek(40 * rate)
  await tick(200)
  const shorter = project(30, 4)
  await app.change({ ...shorter, id: app.engine.project.id })
  expect(app.page()).toContain('/ 0:26')
  await app.player.control('play')
  expect(app.requests.slice(-2)).toEqual([{ op: 'seek', sample: 0 }, { op: 'play' }])
})

it('drops a pending jump when the arrangement changes, but not when only a file arrives', async () => {
  const app = await open()
  const p = app.engine.project
  const seeks = () => app.requests.filter(r => r.op === 'seek')
  app.player.seek(40 * rate)
  await app.change({ ...p, tracks: [p.tracks[0]] })
  await tick(1000)
  expect(seeks()).toEqual([])
  await app.change(p)
  // Clips sit on beats, so a faster tempo moves the second song and the end.
  app.player.seek(40 * rate)
  await app.change({ ...p, tempo: { ...p.tempo, bpm: 180 } })
  await tick(1000)
  expect(seeks()).toEqual([])
  await app.change(p)
  app.player.seek(12 * rate)
  await app.change({ ...p, media: [...p.media, media(5)] })
  await tick(200)
  expect(seeks()).toEqual([{ op: 'seek', sample: 12 * rate }])
})

it('drops a jump made while a new arrangement is being built', async () => {
  const app = await open()
  await app.player.choose('second')
  const song = media(4)
  const p = { ...app.engine.project, media: [...app.engine.project.media, song] }
  await app.change(p)
  let release!: () => void
  app.engine.groupDelay = new Promise(resolve => { release = resolve })
  await app.emit(done(app.job.id, song.id))
  app.player.seek(40 * rate)
  await tick(400)
  const replaced = structuredClone(p)
  Object.assign(replaced.tracks[1].clips[0], { id: newId(), mediaId: song.id, lengthSamples: song.durationSamples })
  await app.change(replaced)
  release()
  await tick(1000)
  expect(app.requests.filter(r => r.op === 'seek')).toEqual([])
})

it('keeps the position bar off until both songs are ready', async () => {
  const p = project()
  expect(bar((await open({ ...p, tracks: [p.tracks[0]] })).page())).toContain('disabled')
  expect(bar((await open(project(), 'failed')).page())).toContain('disabled')
  expect(bar((await open()).page())).not.toContain('disabled')
})

it('marks where one song passes to the other on the bar and in words', async () => {
  const page = (await open()).page()
  // 33 beats at 90 BPM are 22 s, the crossfade lasts 8 s and both songs end at 42 s.
  const mark = page.match(/left:([\d.]+)%;width:([\d.]+)%/)!
  expect(Number(mark[1])).toBeCloseTo(22 / 42 * 100, 3)
  expect(Number(mark[2])).toBeCloseTo(8 / 42 * 100, 3)
  expect(page.replaceAll('<!-- -->', '')).toContain('Passagem de 0:22 a 0:30')
  const p = project()
  expect((await open({ ...p, tracks: [p.tracks[0]] })).page()).not.toContain('Passagem de')
  p.tracks[1].clips[0].fadeInBeats = 0
  const cut = (await open(p)).page()
  expect(cut).not.toContain('Passagem de')
  expect(cut).not.toContain('class="fade"')
})

it('keeps a warning through the automatic seek and clears it on a button', async () => {
  const app = await open()
  await app.player.choose('first')
  await app.emit({})
  await app.emit({ state: 'failed', revision: 2, cancellable: false,
    error: { code: 'MediaUnreadable', path: 'job.path', message: 'Não foi possível ler o áudio.' } })
  const warning = 'Não foi possível ler o áudio.'
  expect(app.page()).toContain(warning)
  app.player.seek(10 * rate)
  await tick(200)
  expect(app.page()).toContain('role="alert"')
  expect(app.page()).toContain(warning)
  await app.player.control('play')
  expect(app.page()).not.toContain(warning)
})

it('plays from the beginning when the arrangement shrinks between seek and play', async () => {
  const app = await open()
  let release!: () => void
  app.engine.seekDelay = new Promise(resolve => { release = resolve })
  app.player.seek(40 * rate)
  const playing = app.player.control('play')
  await tick()
  await app.change({ ...project(30, 4), id: app.engine.project.id })
  release()
  await playing
  await tick(200)
  expect(app.requests.filter(r => r.op === 'seek')).toEqual([
    { op: 'seek', sample: 40 * rate }, { op: 'seek', sample: 0 },
  ])
  expect(app.engine.status).toMatchObject({ state: 'playing', sample: 0 })
})

it('starts from the beginning when play is pressed with the bar at the end', async () => {
  const app = await open()
  app.player.seek(42 * rate)
  await app.player.control('play')
  expect(app.requests.filter(r => r.op === 'seek')).toEqual([{ op: 'seek', sample: 0 }])
  expect(app.requests.slice(-2)).toEqual([{ op: 'seek', sample: 0 }, { op: 'play' }])
})

it('reschedules a jump while a command is still in progress', async () => {
  const app = await open()
  let release!: () => void
  app.engine.seekDelay = new Promise(resolve => { release = resolve })
  app.player.seek(5 * rate)
  const playing = app.player.control('play')
  app.player.seek(20 * rate)
  await tick(200)
  const seeks = () => app.requests.filter(r => r.op === 'seek')
  expect(seeks()).toEqual([{ op: 'seek', sample: 5 * rate }])
  release()
  await playing
  await tick(200)
  expect(seeks()).toEqual([{ op: 'seek', sample: 5 * rate }, { op: 'seek', sample: 20 * rate }])
})

it('keeps a newer bar movement when a command finishes', async () => {
  const app = await open()
  let release!: () => void
  app.engine.seekDelay = new Promise(resolve => { release = resolve })
  app.player.seek(5 * rate)
  const playing = app.player.control('play')
  app.player.seek(20 * rate)
  release()
  await playing
  expect(app.player.snapshot().wanted).toBe(20 * rate)
  await tick(200)
  expect(app.requests.filter(r => r.op === 'seek')).toEqual([
    { op: 'seek', sample: 5 * rate }, { op: 'seek', sample: 20 * rate },
  ])
})

it('keeps the pending jump when pause is pressed', async () => {
  const app = await open()
  await app.player.control('play')
  app.player.seek(20 * rate)
  await app.player.control('pause')
  await tick(200)
  expect(app.requests.filter(r => r.op === 'seek')).toEqual([{ op: 'seek', sample: 20 * rate }])
})

it('clears the pending jump and its timer as soon as a mount starts', async () => {
  const app = await open()
  await app.player.choose('second')
  const song = media(4)
  const p = { ...app.engine.project, media: [...app.engine.project.media, song] }
  await app.change(p)
  let release!: () => void
  app.engine.groupDelay = new Promise(resolve => { release = resolve })
  const timers = vi.getTimerCount()
  app.player.seek(40 * rate)
  expect(vi.getTimerCount()).toBe(timers + 1)
  await app.emit(done(app.job.id, song.id))
  expect(app.player.snapshot()).toMatchObject({ busy: true, wanted: undefined })
  expect(vi.getTimerCount()).toBe(timers)
  await tick(400)
  release()
  await tick(100)
  expect(app.requests.filter(r => r.op === 'seek')).toEqual([])
})

it('converts seconds from the position bar into samples', async () => {
  const app = await open()
  const input = PositionSlider({ player: app.player, sampleRate: rate, now: 0, end: 42, disabled: false })
  input.props.onChange({ target: { value: '12' } } as unknown as ChangeEvent<HTMLInputElement>)
  expect(app.player.snapshot().wanted).toBe(12 * rate)
  await tick(200)
  expect(app.requests.filter(r => r.op === 'seek')).toEqual([{ op: 'seek', sample: 12 * rate }])
})
