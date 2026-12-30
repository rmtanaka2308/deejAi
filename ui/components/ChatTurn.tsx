import { ArrowRight, Ban, Check, Clock, Hourglass, LoaderCircle, MessageCircleQuestionMark, TriangleAlert, Undo2, type LucideIcon } from 'lucide-react'
import { memo, useId, type ReactNode } from 'react'
import type { ChatAct } from '../chat/state'
import { conflictTexts, isShort, outcome, pieceText, timeSpoken, timeText } from '../chat/texts'
import type { ChatAgentKind, ChatOperation, ChatProblemAction, ChatTurn as Turn } from '../contract.generated'
import { Button } from './Button'
import { ChatAnswer } from './ChatAnswer'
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

/**
 * A reader can look up the time without hearing each tick. Both the bar and the proposal keep room for the hourglass
 * and the longest time so nothing shifts during the countdown.
 */
export function TimeLeft({ seconds, row = false }: { seconds: number, row?: boolean }) {
  const short = isShort(seconds)
  return <span role="timer" aria-live="off" aria-label={`Tempo para responder, ${timeSpoken(seconds)}`}
    className="inline-flex items-center gap-1 whitespace-nowrap text-foreground">
    {row && <span className="text-sm">Tempo para responder</span>}
    <span className={'inline-flex items-center gap-1 [&_svg]:size-4 ' + (short ? 'text-warning' : '')}>
      <span className="inline-flex size-4">{short && <Hourglass />}</span>
      <span className="w-[4ch] text-right font-mono text-base font-semibold">{timeText(seconds)}</span>
    </span>
  </span>
}

const names: Record<ChatProblemAction, string> = {
  sendAgain: 'Enviar de novo', applyRest: 'Aplicar o resto', checkAgents: 'Verificar de novo', switchAgent: 'Trocar de agente', chooseModel: 'Trocar de modelo', newConversation: 'Conversa nova',
}

function Titled({ id, title, children }: { id: string, title: string, children: ReactNode }) {
  return <div className="flex flex-col gap-1 pl-6"><p id={id} className="text-sm font-semibold">{title}</p>{children}</div>
}

/**
 * A request, the answer and what can be done about it. `last`: only the last request can still be sent again. `day` draws
 * the texts again when another day starts, because they say today and tomorrow.
 */
export const ChatTurn = memo(function ChatTurn({ agent, turn, last, act, onChoose, onEnter }: {
  agent?: ChatAgentKind, turn: Turn, last: boolean, day: string, act: ChatAct, onChoose: (action: ChatProblemAction) => void, onEnter: () => void
}) {
  const { id: turnId, request, state, answer, changes, heard, proposalId, undoBlocked, problem, retrying, timeLeft } = turn
  const id = useId()
  const [icon, look] = state === 'working' && retrying ? [TriangleAlert, 'text-warning'] : looks[state]
  const told = outcome(turn)
  const solve: Record<ChatProblemAction, ChatOperation | undefined> = {
    sendAgain: { kind: 'sendAgain', turnId }, applyRest: { kind: 'applyRest', turnId }, checkAgents: { kind: 'checkAgents' }, switchAgent: undefined,
    chooseModel: undefined,
    newConversation: { kind: 'newConversation' },
  }
  // Replaying the automatic label would create a manual request without the automatic restrictions.
  const actions = (problem?.actions ?? []).filter(action => !turn.automatic || action !== 'sendAgain' && action !== 'applyRest')
    .sort((a, b) => Number(b === 'applyRest') - Number(a === 'applyRest'))
  const hasFoot = state === 'proposed' || state === 'done' && changes.length > 0 || last && actions.length > 0
  const started = state === 'conflict' && turn.started?.length ? turn.started : undefined
  const canApply = actions.includes('applyRest')
  const list = state !== 'undone' && state !== 'expired' && changes.length > 0 && <ul {...started ? { 'aria-labelledby': id + 'rest' } : { 'aria-label': 'Mudanças' }}
    className={'flex list-none flex-col gap-1 ' + (state === 'proposed' ? '' : 'ml-2 border-l border-cli-line pl-3')}>
    {changes.map(({ what, before, after }, i) => <li key={i} className="flex flex-wrap items-center gap-x-2">
      <span className="min-w-0 wrap-anywhere">{what}</span>
      {before && <span className="text-cli-muted">{before}</span>}
      {before && after && <ArrowRight role="img" aria-label="para" className="size-4 text-cli-muted" />}
      {after && <span className="font-semibold text-cli-accent">{after}</span>}
    </li>)}
  </ul>
  const foot = hasFoot && <div className={'flex flex-wrap items-center gap-2 ' + (state === 'proposed' ? '' : 'pl-6')}>
    {started && !turn.automatic && <p className="text-sm text-cli-muted wrap-anywhere">
      {canApply && <><span id={id + 'applyRest'}>{conflictTexts.applyRest}</span>{' '}</>}
      <span id={id + 'sendAgain'}>{conflictTexts.sendAgain}</span>
    </p>}
    {heard && state !== 'undone' && <span className="min-w-0 text-sm text-cli-muted wrap-anywhere">{heard}</span>}
    {state === 'proposed' && timeLeft !== undefined && <TimeLeft seconds={timeLeft} row />}
    <div className={'flex flex-wrap gap-2 ' + (started ? 'w-full max-[360px]:flex-col' : '')}>
      {state === 'proposed' && proposalId && <>
        <Button variant="cli" onClick={() => act({ kind: 'accept', proposalId })}>Aceitar</Button>
        <Button variant="cliOutline" onClick={() => act({ kind: 'decline', turnId })}>Recusar</Button>
      </>}
      {state === 'done' && changes.length > 0 && <IconButton icon={Undo2} name={turn.automatic ? 'Desfazer rodada' : 'Desfazer pedido'} variant="cliOutline" blocked={undoBlocked}
        onClick={() => act({ kind: 'undo', turnId })} />}
      {last && problem?.code === 'not_logged_in' && <Button variant="cli" onClick={onEnter}>{agent === 'openrouter' ? 'Configurar' : 'Entrar'}</Button>}
      {last && actions.map(action => <Button key={action} variant={action === 'applyRest' ? 'cli' : 'cliOutline'}
        aria-describedby={started && (action === 'applyRest' || action === 'sendAgain') ? id + action : undefined} onClick={() => {
        const operation = solve[action]
        if (operation) void act(operation)
        else onChoose(action)
      }}>{names[action]}</Button>)}
    </div>
  </div>
  return <article data-slot="chat-turn" className="flex flex-col gap-1">
    {turn.automatic ? <p className="rounded-sm bg-cli-surface px-3 py-1 font-semibold text-cli-accent">Rodada automática</p>
      : <p role="group" aria-label="Seu pedido"
      className="flex items-start gap-2 rounded-sm bg-cli-surface px-3 py-1">
      <span aria-hidden="true" className="select-none font-semibold text-cli-accent">&gt;</span>
      <span className="min-w-0 flex-1 wrap-anywhere whitespace-pre-wrap">{request.map((piece, i) =>
        <span key={i} className={piece.kind === 'text' ? undefined : 'font-semibold text-cli-accent'}>{pieceText(piece)}</span>)}</span>
    </p>}
    {answer && <div role="group" aria-label="Resposta" className="flex items-start gap-2 px-1">
      <span aria-hidden="true" className="select-none text-cli-accent">●</span>
      <ChatAnswer text={answer} arriving={state === 'working'} />
    </div>}
    {state === 'proposed' ? <div className="flex flex-col gap-2 rounded-sm border border-cli-border bg-cli-surface px-3 py-2">
      {told && <ChatLine icon={icon} look={look}>{told}</ChatLine>}
      {list}
      {foot}
    </div> : started ? <div className="flex flex-col gap-2">
      <ChatLine icon={icon} look={look}>{told!}</ChatLine>
      <Titled id={id + 'started'} title={conflictTexts.started}>
        <ul aria-labelledby={id + 'started'} className="ml-2 flex list-none flex-col gap-1 border-l border-cli-line pl-3">
          {started.map(({ id, name }) => <li key={id} className="wrap-anywhere">{name}</li>)}
        </ul>
      </Titled>
      {canApply ? <Titled id={id + 'rest'} title={conflictTexts.rest}>{list}</Titled> : <p className="pl-6">{conflictTexts.nothing}</p>}
      {foot}
    </div> : <>
      {told && <ChatLine icon={icon} look={look}>{told}</ChatLine>}
      {list}
      {foot}
    </>}
  </article>
})
