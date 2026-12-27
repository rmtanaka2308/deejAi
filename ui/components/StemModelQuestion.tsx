export type StemModelQuestionProps = {
  open: boolean
  /** Of `readStemModel`. */
  downloadBytes: number
  /** Called once each time it opens. */
  answer: (accepted: boolean) => void
}

/** The terms of the model, before the first download (RNF-12). Not written yet (#483). */
export function StemModelQuestion(_: StemModelQuestionProps) {
  return null
}
