import { useRef } from 'react'
import { AlertDialog, AlertDialogCancel, AlertDialogContent, AlertDialogDescription, AlertDialogFooter, AlertDialogTitle } from './AlertDialog'
import { Button } from './Button'

export type SaveAnswer = 'save' | 'discard' | 'cancel'

/** Asks before the open mix goes away. Esc is the same as Cancelar. Whoever opens it closes it after the answer. */
export function SaveQuestion({ open, onAnswer }: { open: boolean, onAnswer: (answer: SaveAnswer) => void }) {
  // An Enter or a Space already on its way must not decide anything.
  const cancel = useRef<HTMLButtonElement>(null)
  return <AlertDialog open={open} onOpenChange={next => { if (!next) onAnswer('cancel') }}>
    <AlertDialogContent initialFocus={cancel}>
      <AlertDialogTitle>Salvar a mixagem?</AlertDialogTitle>
      <AlertDialogDescription>Se não salvar, você perde o que mudou.</AlertDialogDescription>
      <AlertDialogFooter>
        <Button onClick={() => onAnswer('save')}>Salvar</Button>
        <Button variant="outline" onClick={() => onAnswer('discard')}>Não salvar</Button>
        <AlertDialogCancel ref={cancel}>Cancelar</AlertDialogCancel>
      </AlertDialogFooter>
    </AlertDialogContent>
  </AlertDialog>
}
