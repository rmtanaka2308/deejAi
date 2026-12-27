import type { Request, Response, StemModel } from './contract.generated'

export type StemModelReady =
  | { state: 'ready' }
  /** Follow the job, and separate when it is done. */
  | { state: 'downloading', jobId: string }
  /** What to show. Trying again asks again. */
  | { state: 'refused' | 'failed', message: string }

/**
 * Call it before `separate_stems`. `ask` opens StemModelQuestion and gives the answer, and is only called if the person
 * never accepted. Not written yet (#483).
 */
export async function prepareStemModel(
  _send: (request: Request) => Promise<Response>, _ask: (model: StemModel) => Promise<boolean>,
): Promise<StemModelReady> {
  return { state: 'failed', message: '' }
}
