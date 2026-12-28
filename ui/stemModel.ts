import { errorMessage, isFinished, type createClient } from './commands'
import type { Request, Response, StemModel } from './contract.generated'

export type StemModelReady =
  | { state: 'ready' }
  /** Follow the job, and separate when it is done. */
  | { state: 'downloading', jobId: string }
  /** What to show. Trying again asks again. */
  | { state: 'refused' | 'failed', message: string }

/** What to show when the person gives up. */
const nothing = 'Nada foi baixado.'

/** As the person reads the size of a download. */
export const megabytes = (bytes: number) => Math.round(bytes / 1e6) + ' MB'

/**
 * Call it before `separate_stems`. `ask` opens StemModelQuestion and gives the answer, and is only called if the person
 * never accepted.
 */
export async function prepareStemModel(
  send: (request: Request) => Promise<Response>, ask: (model: StemModel) => Promise<boolean>,
): Promise<StemModelReady> {
  const read = await send({ op: 'readStemModel' })
  if (!read.ok) return { state: 'failed', message: read.error.message }
  const model = read.stemModel!
  if (model.state === 'ready') return { state: 'ready' }
  if (model.state === 'downloading') return { state: 'downloading', jobId: model.jobId! }
  if (!model.accepted && !await ask(model)) return { state: 'refused', message: nothing }
  const started = await send({ op: 'startJob', job: { kind: 'download_stem_model', ...!model.accepted && { accepted: true } } })
  return started.ok ? { state: 'downloading', jobId: started.jobId! } : { state: 'failed', message: started.error.message }
}

/** Why songs cannot be separated: only what to show when the person gave up, or what went wrong and may be tried again. */
export type NoStemModel = string | { failed: string }

/**
 * Everything that comes before songs can be separated: the question, the download and its end. It gives nothing when
 * they can. `show` hears how the download goes, from 0 to 1, and `stop` gives it up.
 */
export async function bringStemModel(
  client: ReturnType<typeof createClient>, ask: (model: StemModel) => Promise<boolean>,
  show: (download: { bytes: number, progress: number }) => void, stop: AbortSignal,
): Promise<NoStemModel | undefined> {
  let bytes = 0
  const model = await prepareStemModel(async request => {
    const response = await client.ask(request)
    if (response.ok && response.stemModel) bytes = response.stemModel.downloadBytes
    return response
  }, ask)
  if (model.state === 'ready') return
  if (model.state !== 'downloading') return model.state === 'refused' ? model.message : { failed: model.message }
  const { jobId } = model
  show({ bytes, progress: 0 })
  return new Promise(resolve => {
    function end(result?: NoStemModel | Promise<NoStemModel | undefined>) {
      leave()
      stop.removeEventListener('abort', cancel)
      resolve(result)
    }
    function cancel() {
      // The download may have ended right now, and then there is nothing to stop.
      client.cancelJob(jobId).catch(() => {})
      end(nothing)
    }
    const leave = client.subscribeJobs(jobs => {
      const job = jobs.find(({ id }) => id === jobId)
      // The app only remembers the last jobs, and a page that was hidden may come too late. The model itself tells how it ended.
      if (!job) return end(bringStemModel(client, ask, show, stop))
      if (!isFinished(job)) return show({ bytes, progress: job.progress ?? 0 })
      if (job.state === 'done') return end()
      end(job.state === 'cancelled' ? nothing : { failed: job.error?.message ?? errorMessage('InternalError') })
    }, () => { /* The next event, or the next look at the page, reads them again. */ })
    if (stop.aborted) cancel()
    else stop.addEventListener('abort', cancel)
  })
}
