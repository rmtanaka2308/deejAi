import { AgentFailure, failureError } from './errors.ts'
import type { AgentKind, AgentModel, Effort, ModelChoice } from './types.ts'

const EFFORTS: readonly Effort[] = ['low', 'medium', 'high', 'xhigh', 'max']

// Aliases, whole names, the ones of the clouds and `[1m]`. It never begins as an option of the program, and never has
// what a shell or a line of JSON gives a meaning to.
const MODEL_ID = /^[A-Za-z0-9][A-Za-z0-9._:/@[\]-]{0,199}$/

/** Of the list, which nobody waits for. */
export const MODEL_TIMEOUT_MS = 10_000
/** Of a change, and the first one also waits for the program to open: 7.5 s for Claude Code 2.1.259 in a busy computer. */
export const MODEL_SWITCH_TIMEOUT_MS = 30_000

/** Every list and every choice goes through here, because both come from outside of the bridge. */
export function checkChoice(agent: AgentKind, { model, effort }: ModelChoice) {
  const isKnown = (model === undefined || MODEL_ID.test(model)) && (effort === undefined || EFFORTS.includes(effort))
  if (!isKnown) throw new AgentFailure(failureError(agent, { cause: 'model_refused' }))
}

/** Levels that the app does not know, as "ultra", are left out. */
export function knownEfforts(levels: unknown): Effort[] {
  return Array.isArray(levels) ? EFFORTS.filter(effort => levels.includes(effort)) : []
}

/** Nothing when the id cannot go back to the program or there is no name to show. */
export function readModel(id: unknown, name: unknown, more: Omit<AgentModel, 'id' | 'name'>): AgentModel[] {
  if (typeof id !== 'string' || !MODEL_ID.test(id) || typeof name !== 'string') return []
  const shown = name.replace(/\p{C}/gu, '').trim().slice(0, 100)
  return shown ? [{ id, name: shown, ...more }] : []
}

/** The entries of a list in an unknown format, each one an object. */
export function entriesOf(list: unknown): Record<string, unknown>[] {
  return Array.isArray(list) ? list.filter(entry => typeof entry === 'object' && entry !== null) : []
}
