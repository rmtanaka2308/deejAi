import { ToggleLeft, ToggleRight } from 'lucide-react'
import { createContext, memo, useContext, useId, useState } from 'react'
import type { ChatAct } from '../chat/state'
import { problemText } from '../chat/texts'
import type { ChatAutoMashup, ChatAutoMode, ChatProblemAction } from '../contract.generated'

/** Shared with ChatDock so the Sala uses the same agent, settings and conversation even while the chat is closed. */
export const Automatic = createContext<{
  mode?: ChatAutoMode
  working: boolean
  retrying?: string
  connected: boolean
  failed?: string
  act: ChatAct
  connect: (button: HTMLButtonElement) => void
  choose: (action: ChatProblemAction) => void
} | undefined>(undefined)

const labels = {
  queued: 'Na fila', preparing: 'Preparando', ready: 'Pronto',
  failed: 'Falhou', cancelled: 'Cancelado', skipped: 'Pulado',
}

const MashupPlan = memo(function MashupPlan({ items }: { items: ChatAutoMashup[] }) {
  const preparing = items.filter(item => item.status === 'preparing').length
  const left = preparing + items.filter(item => item.status === 'queued').length
  const failed = items.filter(item => item.status === 'failed').length
  return <details className="mashup-plan soft">
    <summary>
      <span role="status" aria-atomic="true">
        <strong className="accent">Plano de mashups · {items.length} no total</strong>
        {' · '}{left === 1 ? 'Falta 1' : `Faltam ${left}`}
        {preparing > 0 && ` · Preparando ${preparing}`}
        {failed > 0 && <strong className="warning"> · {failed} {failed === 1 ? 'falha' : 'falhas'}</strong>}
      </span>
    </summary>
    <p>Voz → Base · A previsão pode mudar.</p>
    <ol role="list" aria-label="Plano de mashups" tabIndex={0}>
      {items.map(({ voiceId, baseId, voice, base, status }) =>
        <li key={voiceId + ':' + baseId}>
          <span className="name"><span className="spoken">Voz de </span>{voice}
            <span aria-hidden="true"> → </span><span className="spoken"> sobre a base de </span>{base}</span>
          <strong className={status === 'ready' ? 'ok' : status === 'failed' ? 'warning' : status === 'preparing' ? 'accent' : undefined}>
            {labels[status]}
          </strong>
        </li>)}
    </ol>
  </details>
})

export function AutoMode({ shuffle }: { shuffle?: boolean }) {
  const control = useContext(Automatic)
  const help = useId()
  const [refused, setRefused] = useState(false)
  if (!control) return null
  const { mode, working, retrying, connected, failed, act, connect, choose } = control
  const { on = false, waiting, problem } = mode ?? {}
  const actions = problem?.actions ?? []
  const reason = failed ?? (problem && problemText(problem)) ?? waiting ?? retrying
  const state = failed || problem ? 'Parado' : waiting || retrying ? 'Esperando' : working ? 'Trabalhando' : on ? 'Ligado' : 'Desligado'
  const order = shuffle ? 'mantém a ordem aleatória' : 'pode mudar a ordem, inclusive posições que você escolheu'
  const description = (on ? '' : 'A IA conectada usa sua cota. ')
    + `O DJ ${order}. Sem pedir confirmação, pode criar mashups e trocar transições futuras que você escolheu. `
    + 'Mantém a música atual e as transições já iniciadas.' + (on ? ' Desfaça no chat.' : '')
  const expanded = on || !!failed || !!problem || !!waiting || !!retrying || refused || !!mode?.mashups?.length
  const Toggle = on ? ToggleRight : ToggleLeft
  return <div className={'row auto-mode' + (expanded ? ' expanded' : '')}>
    <button type="button" aria-pressed={on} aria-describedby={help} disabled={!!failed}
      data-tip={!expanded ? description : undefined}
      onClick={async () => setRefused(!await act({ kind: 'setAutoMode', on: !on }))}>
      <Toggle aria-hidden="true" />Modo automático</button>
    <div id={help} className={expanded ? 'soft name' : 'soft'} role={failed ? undefined : 'status'} aria-atomic="true">
      <strong className={failed || problem ? 'warning' : on ? 'accent' : undefined}>{state}</strong>
      {expanded
        ? <>{' · '}{reason ?? description}{problem && ' Quando resolver, ligue o modo de novo.'}{refused && !reason && ' Não foi possível mudar o modo. Tente de novo.'}</>
        : <span className="spoken">{' · '}{description}</span>}
    </div>
    {problem && (!connected
      ? <button type="button" aria-haspopup="dialog" onClick={event => connect(event.currentTarget)}>Conectar IA</button>
      : <>
        {actions.includes('switchAgent') && <button type="button" onClick={() => choose('switchAgent')}>Trocar de agente</button>}
        {actions.includes('chooseModel') && <button type="button" onClick={() => choose('chooseModel')}>Trocar de modelo</button>}
        {actions.includes('checkAgents') && <button type="button" onClick={() => act({ kind: 'checkAgents' })}>Verificar de novo</button>}
        {actions.includes('newConversation') && <button type="button" onClick={() => act({ kind: 'newConversation' })}>Conversa nova</button>}
      </>)}
    {!!mode?.mashups?.length && <MashupPlan items={mode.mashups} />}
  </div>
}
