// What the list of models has (docs/design/configuracoes.md).
import type { ChatAgentKind, ChatModel } from '../contract.generated'
import { plain } from './draft'
import type { ChatState } from './state'
import { agentNames, openRouterDefaultModel, usualModel } from './texts'

export const isFreeOpenRouterModelId = (id: string) =>
  id.length <= 200 && (id === openRouterDefaultModel || /^[A-Za-z0-9_.-]+\/[A-Za-z0-9_.-]+:free$/.test(id))

export type ModelRow = {
  agent: ChatAgentKind
  /** What `chooseModel` asks for. Absent for the default, which can change in the program. */
  id?: string
  name: string
  isDefault: boolean
  isOld: boolean
  isChosen: boolean
}

/** The rows of the agent in `tab`, or of all that are ready while the person searches. */
export function modelRows({ agents, agent: chosen }: ChatState, tab: ChatAgentKind, query: string, withOld: boolean) {
  const words = plain(query).split(/\s+/).filter(Boolean)
  const all = agents.filter(({ agent, ready }) => ready && (words.length || agent === tab)).flatMap(({ agent, models, model }): ModelRow[] => {
    const row = ({ id, name, isDefault, isOld }: ChatModel): ModelRow =>
      ({ agent, id: isDefault ? undefined : id, name, isDefault, isOld, isChosen: agent === chosen && (model ? model.id === id : isDefault) })
    if (agent === 'openrouter') {
      const freeModels = models?.filter(({ id }) => isFreeOpenRouterModelId(id)) ?? []
      if (freeModels.length) return freeModels.map(row)
      const fallback: ModelRow = { agent, name: openRouterDefaultModel, isDefault: true, isOld: false, isChosen: agent === chosen && !model }
      return model && isFreeOpenRouterModelId(model.id) ? [{ ...fallback, ...model, isDefault: false, isChosen: agent === chosen }, fallback] : [fallback]
    }
    if (models?.length) return models.map(row)
    // The program did not tell its models. What was chosen before still counts.
    const usual = { agent, name: usualModel, isDefault: false, isOld: false, isChosen: agent === chosen && !model }
    return model ? [{ ...usual, ...model, isChosen: agent === chosen }, usual] : [usual]
  })
  if (words.length) return { rows: all.filter(({ agent, name }) => words.every(word => plain(name + ' ' + agentNames[agent]).includes(word))), hasOld: false }
  return { rows: all.filter(({ isOld, isChosen }) => withOld || !isOld || isChosen), hasOld: all.some(({ isOld }) => isOld) }
}
