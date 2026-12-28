import { useRef } from 'react'
import { megabytes } from '../stemModel'
import { AlertDialog, AlertDialogCancel, AlertDialogContent, AlertDialogDescription, AlertDialogFooter, AlertDialogTitle } from './AlertDialog'
import { Button } from './Button'

export type StemModelQuestionProps = {
  open: boolean
  /** Of `readStemModel`. */
  downloadBytes: number
  /** Called once each time it opens. */
  answer: (accepted: boolean) => void
}

/** The terms of the model, before the first download (RNF-12). Esc refuses. */
export function StemModelQuestion({ open, downloadBytes, answer }: StemModelQuestionProps) {
  // An Enter or a Space already on its way must not download anything.
  const refuse = useRef<HTMLButtonElement>(null)
  return <AlertDialog open={open} onOpenChange={next => { if (!next) answer(false) }}>
    <AlertDialogContent initialFocus={refuse}
      // The control that opened it leaves when the download starts, so the focus goes to the work (Mashup.tsx). Not by
      // giving it back from here, because the library would choose the button that throws the work away.
      finalFocus={() => {
        const work = document.querySelector<HTMLElement>('.room .job')
        // Later, because React is changing the page now, and the queue would not hear where the focus went.
        if (work) queueMicrotask(() => work.focus())
        return !work
      }}
      // The second half of the double click that opened it must not answer either.
      onClickCapture={event => { if (event.detail > 1) event.stopPropagation() }}>
      <AlertDialogTitle>Separar as músicas?</AlertDialogTitle>
      <AlertDialogDescription render={<div />}>
        <p>O modelo que separa voz e instrumentos é só para uso pessoal e de pesquisa.</p>
        <p className="mt-2">O download é feito uma vez. Suas músicas ficam neste computador.</p>
      </AlertDialogDescription>
      <AlertDialogFooter>
        <AlertDialogCancel ref={refuse}>Recusar</AlertDialogCancel>
        <Button onClick={() => answer(true)}>Aceitar e baixar ({megabytes(downloadBytes)})</Button>
      </AlertDialogFooter>
    </AlertDialogContent>
  </AlertDialog>
}
