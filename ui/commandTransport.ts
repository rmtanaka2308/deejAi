import { getNativeFunction } from '@juce-framework/webview'
import { createClient, isFinished, newId, type Transport } from './commands'
import type { Job } from './contract.generated'

export const nativeTransport: Transport = {
  async send(text) {
    const result = await getNativeFunction('projectRequest')(text)
    if (typeof result !== 'string') throw new Error('O motor enviou uma resposta inválida.')
    return result
  },
  listen(event, receive) {
    const backend = window.__JUCE__.backend
    const handle = backend.addEventListener(event, text => {
      receive(typeof text === 'string' ? text : '')
    })
    return () => backend.removeEventListener(handle)
  },
}

type Client = ReturnType<typeof createClient>

// Resolves with the first delivery that satisfies the condition.
function waitForJobs(client: Client, condition: (jobs: Job[]) => boolean) {
  return new Promise<Job[]>((resolve, reject) => {
    const stop = client.subscribeJobs(jobs => {
      if (!condition(jobs)) return
      // The first delivery may come before `stop` is assigned.
      queueMicrotask(() => stop())
      resolve(jobs)
    }, reject)
  })
}

async function testJobsBeforeReload(client: Client) {
  const quick = await client.startJob({ kind: 'self_test', steps: 3, stepMs: 0, fail: false })
  const broken = await client.startJob({ kind: 'self_test', steps: 1, stepMs: 0, fail: true })
  if (!quick.ok || !broken.ok) return false
  const [first, second] = await waitForJobs(client, jobs => jobs.length === 2 && jobs.every(isFinished))
  if (first.id !== quick.jobId || first.state !== 'done' || first.result?.kind !== 'self_test' || first.result.steps !== 3 ||
      second.id !== broken.jobId || second.state !== 'failed' || second.error?.path !== 'job.fail') return false
  // Still running when the page comes back, which takes far less than its 50 seconds.
  const slow = await client.startJob({ kind: 'self_test', steps: 1000, stepMs: 50, fail: false })
  if (!slow.ok) return false
  await waitForJobs(client, jobs => (jobs[2]?.progress ?? 0) > 0)
  return true
}

async function testJobsAfterReload(client: Client) {
  const jobs = await waitForJobs(client, () => true)
  const slow = jobs[2]
  if (jobs.length !== 3 || !isFinished(jobs[0]) || slow.state !== 'running' || !slow.cancellable) return false
  if (!(await client.cancelJob(slow.id)).ok) return false
  const after = await waitForJobs(client, current => current.every(isFinished))
  return after[2].state === 'cancelled'
}

export async function testCommands() {
  const client = createClient(nativeTransport)
  const initial = await client.read()
  if (!initial.ok) return false
  if (initial.revision === 4) {
    const group = await client.group('Teste', [{ kind: 'set_project_tempo', bpm: 130 }])
    if (!group.ok || !(await client.undo()).ok || !(await client.undo()).ok) return false
    const restored = await client.read()
    return restored.ok && restored.project?.master.volumeDb === 0 && !restored.canUndo &&
      await testJobsAfterReload(client)
  }
  const invalid = await client.execute({ kind: 'set_pan', targetId: newId(), pan: 2 })
  if (invalid.ok || invalid.error.path !== 'command.pan' || invalid.revision !== 0) return false
  // Proves that the app offers the analyses, which a session without them refuses in another way.
  const unknown = await client.readAnalysis(newId())
  if (unknown.ok || unknown.error.code !== 'NotFound' || unknown.error.path !== 'mediaId') return false
  const id = newId()
  let baseline!: () => void
  const ready = new Promise<void>(resolve => { baseline = resolve })
  let stop = () => {}
  const changed = new Promise<boolean>((resolve, reject) => {
    stop = client.subscribe(event => {
      if (event.project && event.revision === 0) baseline()
      if (event.revision === 1) resolve(event.projectId === initial.project?.id && event.canUndo)
    }, reject)
  })
  // Check the native event itself even if a DOM visibility refresh wins the race.
  let detach = () => {}
  const delivered = new Promise<boolean>((resolve, reject) => {
    detach = nativeTransport.listen('projectChanged', text => {
      try {
        const event = JSON.parse(text)
        if (event.revision === 1) resolve(event.affectedIds.includes(id) && event.canUndo)
      } catch (error) { reject(error) }
    })
  })
  try {
    await Promise.race([ready, changed])
    const added = await client.execute({ kind: 'add_track', id, name: 'Teste' })
    if (!added.ok || !added.canUndo || !(await changed) || !(await delivered)) return false
    const before = await client.read()
    const undone = await client.undo()
    const after = await client.read()
    if (!before.ok || before.project?.tracks[0]?.id !== id || !undone.ok || !undone.canRedo ||
        !after.ok || after.revision !== 2 || after.project?.tracks.length !== 0) return false
    if (!(await testJobsBeforeReload(client))) return false
    if (!(await client.beginTransaction('Volume')).ok) return false
    for (const volumeDb of [-3, -6]) {
      if (!(await client.execute({ kind: 'set_volume', targetId: 'master', volumeDb })).ok) return false
    }
    return 'reload'
  } finally {
    stop()
    detach()
  }
}
