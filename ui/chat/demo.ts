// The false agent of the scene page (scenes.html), so the whole flow can be tried without the engine. The app never
// imports this file.
import type { ChatOperation, ChatTurn } from '../contract.generated'
import { chatScenes } from './scenes'
import type { ChatState } from './state'

const [proposal] = chatScenes.proposed.chat.turns, [done] = chatScenes.done.chat.turns
const { blocked: busy } = chatScenes.working.chat, { blocked: waiting } = chatScenes.proposed.chat

/** The chat right after an action. `finish` comes some time after a request. */
export function answerChat(chat: ChatState, action: ChatOperation | { kind: 'finish' }): ChatState {
  const { turns, agent, askFirst } = chat
  const last = (change: Partial<ChatTurn>, blocked?: string): ChatState =>
    ({ ...chat, refusal: undefined, blocked, turns: turns.map((turn, i) => i < turns.length - 1 ? turn : { ...turn, ...change }) })
  const work: Omit<ChatTurn, 'id' | 'request'> = { state: 'working', activity: 'Conferindo a fila', problem: undefined, changes: [], answer: '' }
  switch (action.kind) {
    case 'chooseAgent': return { ...chatScenes.first.chat, askFirst, agent: action.agent }
    case 'addAccount':
    case 'updateAccount':
    case 'removeAccount':
    case 'chooseAccount':
      return chat
    case 'chooseModel': {
      const agents = chat.agents.map(one => one.agent !== action.agent ? one : { ...one, modelProblem: undefined, effort: action.effort,
        model: one.models?.find(({ id }) => id === action.model) })
      return agent === action.agent ? { ...chat, agents, blocked: undefined } : { ...chatScenes.first.chat, askFirst, agents, agent: action.agent }
    }
    case 'newConversation': return { ...chatScenes.first.chat, askFirst, agent }
    case 'checkAgents': return { ...chat, blocked: undefined, agents: chat.agents.map(({ agent }) => ({ agent, ready: true })) }
    case 'setAskFirst': return { ...chat, askFirst: action.on }
    case 'setAutoMode': return { ...chat, autoMode: { on: action.on } }
    case 'setLayout': return { ...chat, layout: action.layout }
    case 'send': return { ...chat, blocked: busy, turns: [...turns, { ...work, id: crypto.randomUUID(), request: action.request }] }
    case 'sendAgain': return last(work, busy)
    case 'stop': return last({ state: 'stopped' })
    case 'decline': return last({ state: 'declined', changes: [], heard: undefined })
    case 'accept': return last({ state: 'done' })
    case 'applyRest': return last({ state: 'done', problem: undefined, started: undefined })
    case 'undo': return last({ state: 'undone' })
    case 'finish': {
      if (turns.at(-1)?.state !== 'working') return chat
      const { id: _, request: _request, ...result } = askFirst ? proposal : done
      return last(result, askFirst ? waiting : undefined)
    }
  }
}
