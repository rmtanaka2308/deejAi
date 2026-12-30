import type { ChatAgent, ChatAgentKind, ChatChange, ChatEffort, ChatPiece, ChatTurn } from '../contract.generated'
import { spokenAnswer } from './markdown'
import type { ChatState } from './state'

export const agentNames: Record<ChatAgentKind, string> = { claude: 'Claude Code', codex: 'Codex', openrouter: 'OpenRouter' }
export const effortNames: Record<ChatEffort, string> = { low: 'Baixo', medium: 'Médio', high: 'Alto', xhigh: 'Muito alto', max: 'Máximo' }
export const usualModel = 'Modelo padrão'
export const openRouterDefaultModel = 'openrouter/free'
/** The model that answers the next request, as far as the app knows: the program may tell no name of the default. */
export const modelInUse = ({ models, model }: ChatAgent) =>
  model ? models?.find(({ id }) => id === model.id) ?? model : models?.find(({ isDefault }) => isDefault)
/** The same for who hears the screen. */
export function modelSpoken(agent: ChatAgent) {
  const { effort, modelProblem } = agent
  const isOpenRouter = agent.agent === 'openrouter'
  const name = modelInUse(agent)?.name ?? (isOpenRouter ? openRouterDefaultModel : 'padrão')
  return `Modelo: ${name}${modelProblem ? ', não disponível' : !isOpenRouter && effort ? ', esforço ' + effortNames[effort].toLowerCase() : ''}`
}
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
export const timeText = (seconds: number) =>
  seconds < 60 ? `${seconds} s` : `${Math.floor(seconds / 60)}:${String(seconds % 60).padStart(2, '0')}`
/** The same for who hears the screen, as "1 minuto e 20 segundos". */
export function timeSpoken(seconds: number) {
  const count = (number: number, unit: string) => number > 0 && `${number} ${unit}${number === 1 ? '' : 's'}`
  return [count(Math.floor(seconds / 60), 'minuto'), count(seconds % 60, 'segundo')].filter(Boolean).join(' e ')
}
/** From here on, the time to answer is a warning. */
export const isShort = (seconds: number) => seconds <= 10

/** A request that did not enter because songs already started, and what each way out of it costs. */
export const conflictTexts = {
  started: 'Já começaram ou estão prestes a tocar', rest: 'Ainda dá para mudar', nothing: 'Não dá mais para fazer essas mudanças.',
  applyRest: 'Aplicar o resto não usa sua cota.', sendAgain: 'Enviar de novo refaz o pedido na IA e usa sua cota.',
}

type Told = { text: string, resetsAt?: string, hint?: string }
const whole = ({ text, resetsAt, hint }: Told) => [text, resetText(resetsAt), hint].filter(Boolean).join(' ')

/** What became of a request. Missing when the rest of it says everything, as an answer that changed nothing. */
export function outcome({ state, changes, question, activity, retrying, problem, movedOn, started, automatic }: ChatTurn): string | undefined {
  const stayed = changes.length ? 'Isto ficou:' : 'Nada mudou.'
  switch (state) {
    case 'working': return retrying ? whole(retrying) : activity ?? 'Pensando…'
    case 'proposed': return question
    case 'done': return changes.length ? 'Mudança feita' : undefined
    case 'undone': return automatic ? 'Rodada desfeita' : 'Pedido desfeito'
    case 'stopped': return (automatic ? 'Rodada interrompida. ' : 'Pedido parado. ') + stayed
    case 'declined': return 'Proposta recusada. ' + stayed
    case 'expired': return movedOn ? 'O prazo da proposta acabou. A música avançou e nada foi aplicado.'
      : 'O prazo acabou. A proposta só vale por um tempo porque a música pode avançar. Nada foi aplicado.'
    case 'conflict': if (started?.length) return 'Nada foi aplicado.'
    // falls through
    case 'failed': return problem && whole(problem)
  }
}

/** What the bar says about the last request while the chat is closed. */
export function pending({ turns }: ChatState) {
  const last = turns.at(-1)
  switch (last?.state) {
    case 'working': return 'Pensando…'
    case 'proposed': return '1 proposta'
    case 'conflict': case 'failed': return last.automatic ? 'Rodada sem alterações' : 'O pedido não entrou'
  }
}

const changeText = ({ what, before, after }: ChatChange) =>
  before && after ? `${what}: de ${before} para ${after}.` : after ? `${what}: ${after}.` : what + '.'

function conflictText({ started, changes, problem, automatic }: ChatTurn) {
  const { started: title, rest, nothing, applyRest, sendAgain } = conflictTexts
  return [`Nada foi aplicado. ${title}: ${started!.map(({ name }) => name).join(', ')}.`,
    ...!automatic && problem?.actions.includes('applyRest') ? [rest + ':', ...changes.map(changeText), applyRest] : [nothing],
    ...automatic ? [] : [sendAgain]].join(' ')
}

/** Everything about a request that a reader hears at once, when it gets there. The pieces of an answer say nothing. */
function turnText(turn: ChatTurn) {
  const { state, answer, changes, heard, timeLeft } = turn
  if (state === 'working') return turn.retrying ? outcome(turn) : 'A IA está pensando.'
  if (state === 'conflict' && turn.started?.length) return conflictText(turn)
  const told = outcome(turn) ?? (state === 'proposed' ? 'Proposta da IA' : undefined)
  const listed = state === 'undone' ? [] : [...changes.map(changeText), heard]
  return [told && (/[.:?]$/.test(told) ? told : told + '.'), ...listed, state === 'done' && spokenAnswer(answer),
    state === 'proposed' && timeLeft && `Você tem ${timeSpoken(timeLeft)} para responder.`].filter(Boolean).join(' ')
}

/** What to tell a person who does not see the screen, when something new happened. */
export function chatAnnouncement(before: ChatState, { refusal, warning, turns, agents, agent }: ChatState) {
  // A conflict can give place to another, with less left to apply.
  const stage = (turn?: ChatTurn) => turn && JSON.stringify([turn.state, turn.proposalId, !!turn.retrying,
    turn.state === 'conflict' && [turn.started, turn.changes, turn.problem]])
  const turn = turns.filter(turn => stage(turn) !== stage(before.turns.find(({ id }) => id === turn.id))).at(-1)
  // The seconds between two states may be lost, so what counts is to pass the limit, and only once.
  const now = turns.at(-1), left = now?.timeLeft
  const last10 = now?.proposalId && left && isShort(left)
    && before.turns.some(({ proposalId, timeLeft }) => proposalId === now.proposalId && timeLeft && !isShort(timeLeft))
  const chosen = agents.find(a => a.agent === agent), last = before.agents.find(a => a.agent === agent)
  return [
    refusal !== before.refusal && refusal,
    turn && (turn.automatic ? 'Rodada automática. ' : '') + turnText(turn),
    last10 && `${left === 1 ? 'Falta' : 'Faltam'} ${timeSpoken(left)} para responder.`,
    warning && !before.warning && whole(warning),
    chosen?.ready && !last?.ready && agentNames[chosen.agent] + ' conectado.',
    chosen?.problem && !last?.problem && whole(chosen.problem),
  ].filter(Boolean).join(' ')
}

export { whole as problemText }
