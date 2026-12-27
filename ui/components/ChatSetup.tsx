import { KeyRound, LoaderCircle } from 'lucide-react'
import type { Ref } from 'react'
import type { ChatAct, ChatState } from '../chat/state'
import { agentNames } from '../chat/texts'
import type { ChatAgentKind } from '../contract.generated'
import { Button } from './Button'
import { ChatLine, spinning } from './ChatTurn'
import { NativeSelect } from './NativeSelect'
import './theme.css'

type Props = { chat: ChatState, act: ChatAct }

/** What is in the place of the first words of a conversation while there is no AI to talk to. */
export function ChatInvitation({ verifying, onConnect }: { verifying: boolean, onConnect: () => void }) {
  return <div data-slot="chat-setup" className="m-auto flex flex-wrap items-center justify-center gap-3 text-cli-muted">
    {verifying ? <ChatLine icon={LoaderCircle} look={spinning}>Verificando…</ChatLine> : <>Conecte uma IA para conversar.
      <Button variant="cliOutline" onClick={onConnect}><KeyRound />Conectar</Button></>}
  </div>
}

/** What the person can change at any time. */
export function ChatSettings({ chat: { agents, agent, askFirst, turns }, act, ref }: Props & { ref: Ref<HTMLSelectElement> }) {
  return <div data-slot="chat-settings" className="border-b border-cli-line bg-cli-surface text-sm">
    <div className="mx-auto flex max-w-[96ch] flex-wrap items-center gap-x-4 gap-y-2 px-4 py-2 max-[760px]:px-3">
      <label className="flex items-center gap-2 text-cli-muted">Agente
        <NativeSelect variant="cli" ref={ref} value={agent} onChange={({ target }) => act({ kind: 'chooseAgent', agent: target.value as ChatAgentKind })}>
          {agents.map(({ agent }) => <option key={agent} value={agent}>{agentNames[agent]}</option>)}
        </NativeSelect></label>
      <label className="flex items-center gap-2 text-cli-muted">Mudanças
        <NativeSelect variant="cli" value={String(askFirst)} onChange={({ target }) => act({ kind: 'setAskFirst', on: target.value === 'true' })}>
          <option value="false">Aplicar direto</option>
          <option value="true">Aprovar antes</option>
        </NativeSelect></label>
      {turns.length > 0 && <span className="min-w-0 text-cli-muted wrap-anywhere">Trocar de agente começa uma conversa nova.</span>}
    </div>
  </div>
}
