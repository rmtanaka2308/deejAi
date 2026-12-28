import { useRef } from 'react'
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
    <AlertDialogContent initialFocus={refuse}>
      <AlertDialogTitle>Separar as músicas?</AlertDialogTitle>
      <AlertDialogDescription render={<div />}>
        <p>O modelo que separa voz e instrumentos é só para uso pessoal e de pesquisa.</p>
        <p className="mt-2">O download é feito uma vez. Suas músicas ficam neste computador.</p>
      </AlertDialogDescription>
      <AlertDialogFooter>
        <AlertDialogCancel ref={refuse}>Recusar</AlertDialogCancel>
        <Button onClick={() => answer(true)}>Aceitar e baixar ({Math.round(downloadBytes / 1e6)} MB)</Button>
      </AlertDialogFooter>
    </AlertDialogContent>
  </AlertDialog>
}
