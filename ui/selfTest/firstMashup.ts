// A false app where nobody made a mashup yet, so the model that separates the songs is missing (#483). It answers like the
// real one and does nothing by itself: the test says how far the download goes. For room/MashupWork.test.tsx, and for
// testMashupWork.tsx in a real page.
import { isFinished, type Transport } from '../commands'
import type { Job, Request, Response, RoomOperation, RoomStatus, StemModel } from '../contract.generated'

const about = { ok: true, revision: 0, canUndo: false, canRedo: false } as const
export const [mare, lume, brisa] = [['s1', 'Maré'], ['s2', 'Lume'], ['s3', 'Brisa']]
  .map(([id, name]) => ({ id, name, ready: true, seconds: 240 }))

export function firstMashup(first: Partial<RoomStatus> = {}, known: Partial<StemModel> = {}) {
  let room: RoomStatus = { revision: 1, blocked: {}, queue: [mare, lume, brisa], notices: [], ...first }
  let model: StemModel = { state: 'missing', accepted: false, downloadBytes: 84_141_911, ...known }
  /** The number of the last change to a job. The app also counts the ones that it forgot. */
  let jobsRevision = 0
  let downloads = 0
  let job: Job | undefined = model.state === 'downloading' ? begin() : undefined
  const asked: Request[] = [], listeners = new Set<{ event: string, receive(text: string): void }>()

  function begin(): Job {
    return { id: 'j' + ++downloads, revision: ++jobsRevision, kind: 'download_stem_model', state: 'running', cancellable: true }
  }
  function tell(event: string, body: object) {
    for (const listener of listeners) if (listener.event === event) listener.receive(JSON.stringify(body))
  }
  /** What the person asked changes in the Sala. */
  function after(action: RoomOperation): Partial<RoomStatus> {
    const name = (id: string) => room.queue.find(song => song.id === id)!.name
    if (action.kind === 'chooseMashup')
      return { mashup: { kind: 'choosing', pairs: [{ voiceId: mare.id, baseId: lume.id, reason: 'Mesmo ritmo e tom.' }] } }
    if (action.kind === 'cancelMashup') return { mashup: undefined }
    if (action.kind !== 'makeMashup') return {}
    return { mashup: { kind: 'making', voice: name(action.voiceId), base: name(action.baseId), step: 'separating', progress: 0 } }
  }
  function answer(request: Request): Partial<Response> {
    switch (request.op) {
      case 'readRoom': return { room }
      case 'readChat': return { chat: { revision: 1, agents: [], askFirst: false, turns: [] } }
      case 'readTransport':
        return { transport: { state: room.playback?.state ?? 'stopped', sample: 0, sampleRate: 48000, output: 'ready' } }
      case 'readStemModel': return { stemModel: model }
      case 'listJobs': return { jobs: job ? [job] : [], jobsRevision }
      case 'startJob':
        if (model.state !== 'downloading') job = begin()
        model = { ...model, accepted: true, state: 'downloading', jobId: job!.id }
        return { jobId: job!.id }
      // The download still takes a moment to stop, but another one can already start.
      case 'cancelJob':
        model = { ...model, state: 'missing', jobId: undefined }
        return {}
      case 'room':
        room = { ...room, revision: room.revision + 1, ...after(request.action) }
        return { room }
    }
    return {}
  }

  const app = {
    transport: {
      async send(text) {
        const request: Request = JSON.parse(text)
        if (!/^(read|list)/.test(request.op)) asked.push(request)
        return JSON.stringify(app.instead?.(request) ?? { ...about, ...answer(request) })
      },
      listen(event, receive) {
        const listener = { event, receive }
        listeners.add(listener)
        return () => { listeners.delete(listener) }
      },
    } as Transport,
    /** What the page asked the app to do since the last time. */
    asked: () => asked.splice(0),
    /** Answers in the place of the app, when it gives something. */
    instead: undefined as ((request: Request) => object | undefined) | undefined,
    /** Something changes in the Sala by itself. */
    change(next: Partial<RoomStatus>) {
      room = { ...room, revision: room.revision + 1, ...next }
      tell('roomChanged', room)
    },
    /** How much of the model arrived, or how the download ended. A hidden page does not hear it. */
    download(next: Partial<Job>, heard = true) {
      job = { ...job!, ...next, revision: ++jobsRevision }
      if (isFinished(job)) model = { ...model, state: job.state === 'done' ? 'ready' : 'missing', jobId: undefined }
      if (heard) tell('jobChanged', job)
    },
    /** The app only remembers the last jobs. */
    forget() { job = undefined },
  }
  return app
}
