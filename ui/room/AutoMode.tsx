import { ToggleLeft, ToggleRight } from 'lucide-react'
import { createContext, useContext, useId, useState } from 'react'
import type { ChatAct } from '../chat/state'
import { problemText } from '../chat/texts'
import type { ChatAutoMode, ChatProblemAction } from '../contract.generated'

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
  const order = shuffle ? 'mantém a ordem aleatória' : 'ajusta a ordem'
  const description = on
    ? `A IA ${order} e aplica as mudanças direto. Veja o que mudou e desfaça no chat.`
    : `A IA conectada usa sua cota. Ela ${order}, faz as transições e mistura a voz de uma música com a base de outra sem pedir confirmação.`
  const Toggle = on ? ToggleRight : ToggleLeft
  return <div className="row auto-mode">
    <button type="button" aria-pressed={on} aria-describedby={help} disabled={!!failed}
      onClick={async () => setRefused(!await act({ kind: 'setAutoMode', on: !on }))}>
      <Toggle aria-hidden="true" />Modo automático</button>
    <div id={help} className="soft name" role={failed ? undefined : 'status'} aria-atomic="true">
      <strong className={failed || problem ? 'warning' : on ? 'accent' : undefined}>{state}</strong>
      {' · '}{reason ?? description}
      {problem && ' Quando resolver, ligue o modo de novo.'}
      {refused && !reason && ' Não foi possível mudar o modo. Tente de novo.'}
    </div>
    {problem && (!connected
      ? <button type="button" aria-haspopup="dialog" onClick={event => connect(event.currentTarget)}>Conectar IA</button>
      : <>
        {actions.includes('switchAgent') && <button type="button" onClick={() => choose('switchAgent')}>Trocar de agente</button>}
        {actions.includes('chooseModel') && <button type="button" onClick={() => choose('chooseModel')}>Trocar de modelo</button>}
        {actions.includes('checkAgents') && <button type="button" onClick={() => act({ kind: 'checkAgents' })}>Verificar de novo</button>}
        {actions.includes('newConversation') && <button type="button" onClick={() => act({ kind: 'newConversation' })}>Conversa nova</button>}
      </>)}
  </div>
}
