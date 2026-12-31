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
 * Asks whether to recover an unsaved mix left behind when the app closed unexpectedly (#236).
 * Esc is the same as Agora não. The question about what is not saved comes first.
 */
export function RecoveryQuestion({ project, act }: { project: RoomState['project'], act: (action: RoomAction) => void }) {
  // An Enter or a Space already on its way must not delete or recover anything.
  const later = useRef<HTMLButtonElement>(null)
  const offer = !project?.asking && project?.offer?.kind === 'recovery' ? project.offer : undefined
  // The dialog is still drawn for a moment after the answer.
  const last = useRef(offer)
  if (offer) last.current = offer
  const shown = last.current
  const answer = (choice: 'recover' | 'delete' | 'later') => {
    if (offer) act({ type: 'answerProjectOffer', id: offer.id, answer: choice })
  }
  return <AlertDialog open={!!offer} onOpenChange={next => { if (!next) answer('later') }}>
    {shown && <AlertDialogContent initialFocus={later}>
      <AlertDialogTitle>Recuperar a última mixagem?</AlertDialogTitle>
      <AlertDialogDescription render={<div />}>
        <p>O deejAi fechou antes de você salvar. Guardamos uma mixagem com {shown.songCount} {shown.songCount === 1 ? 'música' : 'músicas'}, de {when(shown.copiedAt)}. As últimas mudanças podem não estar nela.</p>
        <p className="mt-2">Se apagar, não dá para recuperar depois.</p>
      </AlertDialogDescription>
      <AlertDialogFooter>
        <Button onClick={() => answer('recover')}>Recuperar</Button>
        <Button variant="outline" className="border-destructive text-destructive" onClick={() => answer('delete')}>Apagar</Button>
        <AlertDialogCancel ref={later}>Agora não</AlertDialogCancel>
      </AlertDialogFooter>
    </AlertDialogContent>}
  </AlertDialog>
}
