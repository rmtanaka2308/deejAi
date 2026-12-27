import type { createClient } from './commands'

type Client = Pick<ReturnType<typeof createClient>, 'readSpectrum'>
type Piece = { firstStep: number; stepsPerSecond: number; unitDb: number; bars: number; levels: Uint8Array }

/** Where a song is in the project, with the numbers of its clip. The start is in samples of the project. */
export type SongPlace = { startSample: number; sourceOffsetSamples: number; speed: number }

/**
 * The sample of the original file that is heard at a sample of the project. The levels are measured on that file.
 * Before `startSample` the song is silent, but this may still find a part of the file that was cut: draw nothing there.
 */
export const fileSample = ({ startSample, sourceOffsetSamples, speed }: SongPlace, sample: number) =>
  sourceOffsetSamples + (sample - startSample) * speed

const pieceSeconds = 30
// The next piece is asked for this long before it is needed.
const aheadSeconds = 10
// Asking is also what makes a song without levels be measured, which takes a moment.
const retryMs = 1000
// A request that never answers stops blocking retries after this long, without spawning concurrent requests before then.
const timeoutMs = 5000

/**
 * The strength of a song in each bar, to draw at any moment. It reads the song in pieces of 30 s, ahead of the music,
 * and keeps them, so make one for each song and let it go with the song.
 */
export function createSpectrum(client: Client, mediaId: string, sampleRate: number) {
  const pieces = new Map<number, Piece>()
  // When each missing piece may be asked for. While an answer is on its way, this holds the timeout deadline.
  const nextTry = new Map<number, number>()
  const attempts = new Map<number, number>()
  let unmeasurable = false
  let edges: readonly number[] | undefined

  async function ask(index: number) {
    if (unmeasurable || pieces.has(index) || performance.now() < (nextTry.get(index) ?? 0)) return
    const attempt = (attempts.get(index) ?? 0) + 1
    attempts.set(index, attempt)
    nextTry.set(index, performance.now() + timeoutMs)
    const startSample = index * pieceSeconds * sampleRate
    try {
      const response = await client.readSpectrum(mediaId, { startSample, endSample: startSample + pieceSeconds * sampleRate })
      const spectrum = response.ok ? response.spectrum : undefined
      // The song could not be measured, and asking again would not help.
      if (spectrum?.state === 'none') {
        unmeasurable = true
        return
      }
      if (spectrum?.state === 'ready') {
        const { firstStep = 0, stepsPerSecond = 0, unitDb = 0, edgesHz = [], levels = '' } = spectrum
        if (!edges && edgesHz.length > 1) edges = edgesHz
        pieces.set(index, {
          firstStep, stepsPerSecond, unitDb, bars: edgesHz.length - 1,
          levels: Uint8Array.from(atob(levels), char => char.charCodeAt(0)),
        })
        return
      }
    } catch {
      // The bars wait, and the music goes on. The next try may work.
    }
    // Only the latest attempt schedules a retry, so a late failure never overrides a newer request.
    if (attempts.get(index) === attempt) nextTry.set(index, performance.now() + retryMs)
  }

  return {
    /** Band edges in Hz, once any piece of the song has arrived. */
    edgesHz: () => edges,
    /**
     * The level of each bar in dB above silence, from the lowest sounds to the highest, at a sample of the original
     * file. Call it for each drawing. It gives nothing while the levels are on their way, and outside the song.
     */
    at(sample: number): Float32Array | undefined {
      if (!(sample >= 0)) return
      const seconds = sample / sampleRate
      const index = Math.floor(seconds / pieceSeconds)
      void ask(index)
      const piece = pieces.get(index)
      if (!piece) return
      void ask(Math.floor((seconds + aheadSeconds) / pieceSeconds))

      const position = seconds * piece.stepsPerSecond, step = Math.floor(position), part = position - step
      const level = (from: Piece | undefined, step: number, bar: number) =>
        from?.levels[(step - from.firstStep) * from.bars + bar]
      if (level(piece, step, 0) === undefined) return
      const result = new Float32Array(piece.bars)
      for (let bar = 0; bar < piece.bars; ++bar) {
        const now = level(piece, step, bar) ?? 0
        // The next step may be the first of the next piece. After the last one of the song, the level stays.
        const next = level(piece, step + 1, bar) ?? level(pieces.get(index + 1), step + 1, bar) ?? now
        result[bar] = piece.unitDb * (now + (next - now) * part)
      }
      return result
    },
  }
}
