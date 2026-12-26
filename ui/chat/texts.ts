import type { ChatChange, ChatPiece, ChatTurn } from '../contract.generated'
import type { ChatState } from './state'

export const agentNames = { claude: 'Claude Code', codex: 'Codex' }
export const pieceText = (piece: ChatPiece) => piece.kind === 'text' ? piece.text : '@' + piece.name

/** When the limit of the plan comes back, where the person is. Empty when it is not known, or already came back. */
export function resetText(at?: string, now = new Date()) {
  const reset = new Date(at ?? NaN)
  if (!(reset > now)) return ''
  const tomorrow = new Date(now)
  tomorrow.setDate(now.getDate() + 1)
  const day = reset.toDateString() === now.toDateString() ? ''
    : reset.toDateString() === tomorrow.toDateString() ? 'amanhã '
    : `em ${reset.toLocaleDateString('pt-BR', { day: 'numeric', month: 'long' })} `
  const time = reset.toLocaleTimeString('pt-BR', { hour: '2-digit', minute: '2-digit' })
  return `Renova ${day}${reset.getHours() === 1 ? 'à' : 'às'} ${time}.`
}

/** The time left to answer, as "1:20" and "59 s". */
export const timeText = (_seconds: number) => ''
/** The same for who hears the screen, as "1 minuto e 20 segundos". */
export const timeSpoken = (_seconds: number) => ''

type Told = { text: string, resetsAt?: string, hint?: string }
const whole = ({ text, resetsAt, hint }: Told) => [text, resetText(resetsAt), hint].filter(Boolean).join(' ')

/** What became of a request. Missing when the rest of it says everything, as an answer that changed nothing. */
export function outcome({ state, changes, question, activity, retrying, problem }: ChatTurn): string | undefined {
  const stayed = changes.length ? 'Isto ficou:' : 'Nada mudou.'
  switch (state) {
    case 'working': return retrying ? whole(retrying) : activity ?? 'Pensando…'
    case 'proposed': return question
    case 'done': return changes.length ? 'Mudança feita' : undefined
    case 'undone': return 'Pedido desfeito'
    case 'stopped': return 'Pedido parado. ' + stayed
    case 'declined': return 'Proposta recusada. ' + stayed
    case 'conflict': case 'failed': return problem && whole(problem)
  }
}

/** What the bar says about the last request while the chat is closed. */
export function pending({ turns }: ChatState) {
  switch (turns.at(-1)?.state) {
    case 'working': return 'Pensando…'
    case 'proposed': return '1 proposta'
    case 'conflict': case 'failed': return 'O pedido não entrou'
  }
}

const changeText = ({ what, before, after }: ChatChange) =>
  before && after ? `${what}: de ${before} para ${after}.` : after ? `${what}: ${after}.` : what + '.'

/** Everything about a request that a reader hears at once, when it gets there. The pieces of an answer say nothing. */
function turnText(turn: ChatTurn) {
  const { state, answer, changes, heard } = turn
  if (state === 'working') return turn.retrying ? outcome(turn) : 'A IA está pensando.'
  const told = outcome(turn) ?? (state === 'proposed' ? 'Proposta da IA' : undefined)
  const listed = state === 'undone' ? [] : [...changes.map(changeText), heard]
  return [told && (/[.:?]$/.test(told) ? told : told + '.'), ...listed, state === 'done' && answer].filter(Boolean).join(' ')
}

/** What to tell a person who does not see the screen, when something new happened. */
export function chatAnnouncement(before: ChatState, { refusal, warning, turns, agents, agent }: ChatState) {
  const stage = (turn?: ChatTurn) => turn && [turn.state, turn.proposalId, !!turn.retrying].join()
  const turn = turns.filter(turn => stage(turn) !== stage(before.turns.find(({ id }) => id === turn.id))).at(-1)
  const chosen = agents.find(a => a.agent === agent), last = before.agents.find(a => a.agent === agent)
  return [
    refusal !== before.refusal && refusal,
    turn && turnText(turn),
    warning && !before.warning && whole(warning),
    chosen?.ready && !last?.ready && agentNames[chosen.agent] + ' conectado.',
    chosen?.problem && !last?.problem && whole(chosen.problem),
  ].filter(Boolean).join(' ')
}

export { whole as problemText }
