import { CircleCheck, CircleX, LoaderCircle } from 'lucide-react'
import type { ChatAct, ChatState } from '../chat/state'
import { agentNames, problemText } from '../chat/texts'
import { Button } from './Button'
import { ChatLine, spinning } from './ChatTurn'
import { NativeSelect } from './NativeSelect'
import './theme.css'

type Props = { chat: ChatState, act: ChatAct }

/** What is missing before the first request: an agent, or its account. */
export function ChatSetup({ chat: { agents, agent: chosen, blocked }, act }: Props) {
  return <div data-slot="chat-setup" className="flex flex-col items-start gap-2 rounded-sm border border-cli-border bg-cli-surface px-3 py-2">
    {!chosen && <p className="text-sm font-semibold text-cli-accent">{blocked}</p>}
    <ul className="flex list-none flex-col gap-2 self-stretch">{agents.map(({ agent, ready, problem }) =>
      <li key={agent} className="flex flex-wrap items-center gap-2">
        <div className="min-w-[20ch] flex-1">
          {ready ? <ChatLine icon={CircleCheck} look="text-success">{agentNames[agent] + ' conectado'}</ChatLine>
            : problem ? <ChatLine icon={CircleX} look="text-destructive">{problemText(problem)}</ChatLine>
            : <ChatLine icon={LoaderCircle} look={spinning}>{`Verificando o ${agentNames[agent]}…`}</ChatLine>}
        </div>
        {agent !== chosen && <Button variant={ready ? 'cli' : 'cliOutline'}
          onClick={() => act({ kind: 'chooseAgent', agent })}>Usar {agentNames[agent]}</Button>}
      </li>)}</ul>
    {agents.some(({ problem }) => problem?.actions.includes('checkAgents')) &&
      <Button variant="cliOutline" onClick={() => act({ kind: 'checkAgents' })}>Verificar de novo</Button>}
  </div>
}

/** What the person can change at any time. Who answers is in ChatModels.tsx. */
export function ChatSettings({ chat: { askFirst }, act }: Props) {
  return <div data-slot="chat-settings" className="border-b border-cli-line bg-cli-surface text-sm">
    <div className="mx-auto flex max-w-[96ch] flex-wrap items-center gap-x-4 gap-y-2 px-4 py-2 max-[760px]:px-3">
      <label className="flex items-center gap-2 text-cli-muted">Mudanças
        <NativeSelect variant="cli" value={String(askFirst)} onChange={({ target }) => act({ kind: 'setAskFirst', on: target.value === 'true' })}>
          <option value="false">Aplicar direto</option>
          <option value="true">Aprovar antes</option>
        </NativeSelect></label>
    </div>
  </div>
}
