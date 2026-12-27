import type { Request, Response, StemModel } from './contract.generated'

export type StemModelReady =
  | { state: 'ready' }
  /** Follow the job, and separate when it is done. */
  | { state: 'downloading', jobId: string }
  /** What to show. Trying again asks again. */
  | { state: 'refused' | 'failed', message: string }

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
  if (!model.accepted && !await ask(model)) return { state: 'refused', message: 'Nada foi baixado.' }
  const started = await send({ op: 'startJob', job: { kind: 'download_stem_model', ...!model.accepted && { accepted: true } } })
  return started.ok ? { state: 'downloading', jobId: started.jobId! } : { state: 'failed', message: started.error.message }
}
