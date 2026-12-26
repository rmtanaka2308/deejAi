import { ArrowRight, Ban, Check, Clock, LoaderCircle, MessageCircleQuestionMark, TriangleAlert, Undo2, type LucideIcon } from 'lucide-react'
import { memo } from 'react'
import type { ChatAct } from '../chat/state'
import { outcome, pieceText } from '../chat/texts'
import type { ChatOperation, ChatProblemAction, ChatTurn as Turn } from '../contract.generated'
import { Button } from './Button'
import { IconButton } from './IconButton'
import './theme.css'

/** The movement itself is in the Sala (room.css), which is always over the chat. */
export const spinning = 'text-cli-accent [&_svg]:[animation:turn_var(--motion-turn)]'
const looks: Record<Turn['state'], [LucideIcon, string]> = {
  working: [LoaderCircle, spinning],
  proposed: [MessageCircleQuestionMark, 'text-cli-accent'],
  done: [Check, 'text-success'],
  undone: [Undo2, 'text-cli-muted'],
  stopped: [Ban, 'text-cli-muted'],
  declined: [Ban, 'text-cli-muted'],
  expired: [Clock, 'text-cli-muted'],
  conflict: [TriangleAlert, 'text-warning'],
  failed: [TriangleAlert, 'text-destructive'],
}

/** A line with a picture that says how bad it is. The words stay easy to read. */
export function ChatLine({ icon: Icon, look, children }: { icon: LucideIcon, look: string, children: string }) {
  return <p data-slot="chat-line" className={'flex items-start gap-2 [&_svg]:mt-1 [&_svg]:size-4 [&_svg]:shrink-0 ' + look}>
    <Icon /><span className="min-w-0 wrap-anywhere text-foreground">{children}</span>
  </p>
}

const names: Record<ChatProblemAction, string> = {
  sendAgain: 'Enviar de novo', applyRest: 'Aplicar o resto', checkAgents: 'Verificar de novo', switchAgent: 'Trocar de agente', newConversation: 'Conversa nova',
}

/**
 * A request, the answer and what can be done about it. `last`: only the last request can still be sent again. `day` draws
 * the texts again when another day starts, because they say today and tomorrow.
 */
export const ChatTurn = memo(function ChatTurn({ turn, last, act, onSwitch }: {
  turn: Turn, last: boolean, day: string, act: ChatAct, onSwitch: () => void
}) {
  const { id: turnId, request, state, answer, changes, heard, proposalId, undoBlocked, problem, retrying } = turn
  const [icon, look] = state === 'working' && retrying ? [TriangleAlert, 'text-warning'] : looks[state]
  const told = outcome(turn)
  const solve: Record<ChatProblemAction, ChatOperation | undefined> = {
    sendAgain: { kind: 'sendAgain', turnId }, applyRest: undefined, checkAgents: { kind: 'checkAgents' }, switchAgent: undefined,
    newConversation: { kind: 'newConversation' },
  }
  const hasFoot = state === 'proposed' || state === 'done' && changes.length > 0 || last && !!problem?.actions.length
  const decline = { kind: 'decline', turnId } as const
  const list = state !== 'undone' && changes.length > 0 && <ul aria-label="Mudanças"
    className={'flex list-none flex-col gap-1 ' + (state === 'proposed' ? '' : 'ml-2 border-l border-cli-line pl-3')}>
    {changes.map(({ what, before, after }, i) => <li key={i} className="flex flex-wrap items-center gap-x-2">
      <span className="min-w-0 wrap-anywhere">{what}</span>
      {before && <span className="text-cli-muted">{before}</span>}
      {before && after && <ArrowRight role="img" aria-label="para" className="size-4 text-cli-muted" />}
      {after && <span className="font-semibold text-cli-accent">{after}</span>}
    </li>)}
  </ul>
  const foot = hasFoot && <div className={'flex flex-wrap items-center gap-2 ' + (state === 'proposed' ? '' : 'pl-6')}>
    {heard && state !== 'undone' && <span className="min-w-0 text-sm text-cli-muted wrap-anywhere">{heard}</span>}
    <div className="flex flex-wrap gap-2">
      {state === 'proposed' && proposalId && <>
        <Button variant="cli" onClick={() => act({ kind: 'accept', proposalId })}>Aceitar</Button>
        <Button variant="cliOutline" onClick={() => act(decline)}>Recusar</Button>
      </>}
      {state === 'done' && changes.length > 0 && <IconButton icon={Undo2} name="Desfazer pedido" variant="cliOutline" blocked={undoBlocked}
        onClick={() => act({ kind: 'undo', turnId })} />}
      {last && problem?.actions.map(action => <Button key={action} variant="cliOutline" onClick={() => {
        const operation = solve[action]
        if (operation) void act(operation)
        else onSwitch()
      }}>{state === 'conflict' && action === 'sendAgain' ? 'Refazer pedido' : names[action]}</Button>)}
      {last && state === 'conflict' && <Button variant="cliOutline" onClick={() => act(decline)}>Descartar</Button>}
    </div>
  </div>
  return <article data-slot="chat-turn" className="flex flex-col gap-1">
    <p role="group" aria-label="Seu pedido"
      className="flex items-start gap-2 rounded-sm bg-cli-surface px-3 py-1">
      <span aria-hidden="true" className="select-none font-semibold text-cli-accent">&gt;</span>
      <span className="min-w-0 flex-1 wrap-anywhere whitespace-pre-wrap">{request.map((piece, i) =>
        <span key={i} className={piece.kind === 'text' ? undefined : 'font-semibold text-cli-accent'}>{pieceText(piece)}</span>)}</span>
    </p>
    {answer && <p role="group" aria-label="Resposta" className="flex items-start gap-2 px-1">
      <span aria-hidden="true" className="select-none text-cli-accent">●</span>
      <span className="min-w-0 flex-1 wrap-anywhere whitespace-pre-wrap">{answer}</span>
    </p>}
    {state === 'proposed' ? <div className="flex flex-col gap-2 rounded-sm border border-cli-border bg-cli-surface px-3 py-2">
      {told && <ChatLine icon={icon} look={look}>{told}</ChatLine>}
      {list}
      {foot}
    </div> : <>
      {told && <ChatLine icon={icon} look={look}>{told}</ChatLine>}
      {list}
      {foot}
    </>}
  </article>
})
