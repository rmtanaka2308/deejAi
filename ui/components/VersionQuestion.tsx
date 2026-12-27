import { useRef } from 'react'
import type { RoomAction, RoomState } from '../room/state'
import { AlertDialog, AlertDialogCancel, AlertDialogContent, AlertDialogDescription, AlertDialogFooter, AlertDialogTitle } from './AlertDialog'
import { Button } from './Button'

const hour = new Intl.DateTimeFormat('pt-BR', { hour: '2-digit', minute: '2-digit' })
const date = new Intl.DateTimeFormat('pt-BR', { day: '2-digit', month: '2-digit', year: 'numeric' })

/** On the clock of the person: hoje às 21:40, ontem às 19:05, 23/12/2026 às 23:59. */
function when(time: string) {
  const then = new Date(time), yesterday = new Date()
  const today = date.format(yesterday)
  yesterday.setDate(yesterday.getDate() - 1)
  const day = date.format(then)
  return `${day === today ? 'hoje' : day === date.format(yesterday) ? 'ontem' : day} às ${hour.format(then)}`
}

/**
 * Asks which version of a project to open: the automatic copy or the saved one. Esc is the same as Cancelar. The question
 * about what is not saved comes first.
 */
export function VersionQuestion({ project, act }: { project: RoomState['project'], act: (action: RoomAction) => void }) {
  // An Enter or a Space already on its way must not decide anything.
  const cancel = useRef<HTMLButtonElement>(null)
  const offer = !project?.asking && project?.offer?.kind === 'version' ? project.offer : undefined
  // The dialog is still drawn for a moment after the answer.
  const last = useRef(offer)
  if (offer) last.current = offer
  const shown = last.current
  const answer = (answer: 'copy' | 'saved' | 'cancel') => {
    if (offer) act({ type: 'answerProjectOffer', id: offer.id, answer })
  }
  return <AlertDialog open={!!offer} onOpenChange={next => { if (!next) answer('cancel') }}>
    {shown && <AlertDialogContent initialFocus={cancel}>
      <AlertDialogTitle>Qual versão você quer abrir?</AlertDialogTitle>
      <AlertDialogDescription render={<div />}>
        <p>“{shown.name}” tem uma cópia automática mais nova que a versão salva.</p>
        <p className="mt-2">Cópia automática: {when(shown.copiedAt)}</p>
        <p>Versão salva: {when(shown.savedAt)}</p>
        <p className="mt-2">Nenhuma das duas será apagada agora.</p>
      </AlertDialogDescription>
      <AlertDialogFooter>
        <Button onClick={() => answer('copy')}>Abrir a cópia</Button>
        <Button variant="outline" onClick={() => answer('saved')}>Abrir a versão salva</Button>
        <AlertDialogCancel ref={cancel}>Cancelar</AlertDialogCancel>
      </AlertDialogFooter>
    </AlertDialogContent>}
  </AlertDialog>
}
