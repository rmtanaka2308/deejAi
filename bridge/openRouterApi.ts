import { AgentFailure, failureError, type FailureCause } from './errors.ts'
import { entriesOf, MODEL_TIMEOUT_MS, readModel } from './models.ts'
import type { AgentCommandOptions, AgentModel, AgentStatus } from './types.ts'

export const FREE_ROUTER = 'openrouter/free'
const defaultModel: AgentModel = {
  id: FREE_ROUTER, name: 'Automático · modelos gratuitos', efforts: [], isDefault: true, isOld: false,
}

// Modifiers such as :online may cost extra, even on a free model.
export function freeModel(id: unknown): id is string {
  return typeof id === 'string' && id.length <= 200 &&
    (id === FREE_ROUTER || /^[A-Za-z0-9_.-]+\/[A-Za-z0-9_.-]+:free$/.test(id))
}

export function failure(cause: FailureCause) {
  return new AgentFailure(failureError('openrouter', { cause }))
}

export function apiKey(options?: AgentCommandOptions) {
  const key = (options?.env ?? process.env).OPENROUTER_API_KEY?.trim()
  if (!key || /\s/.test(key)) throw failure('not_logged_in')
  return key
}

function statusCause(code: number): FailureCause {
  if (code === 401) return 'not_logged_in'
  if (code === 402) return 'out_of_credit'
  if (code === 403) return 'account_blocked'
  if (code === 429) return 'usage_limit_reached'
  if (code === 404) return 'model_refused'
  if (code >= 500 || code === 408) return 'service_unavailable'
  return 'agent_error'
}

// Never relay HTTP error text, headers or a provider's diagnostic payload to the app.
export async function request(key: string, path: 'key' | 'models' | 'chat/completions', signal: AbortSignal, body?: object) {
  let response: Response
  try {
    response = await fetch('https://openrouter.ai/api/v1/' + path, {
      method: body ? 'POST' : 'GET', redirect: 'error', signal,
      headers: { authorization: 'Bearer ' + key, 'content-type': 'application/json' },
      body: body ? JSON.stringify(body) : undefined,
    })
  } catch {
    throw failure('no_connection')
  }
  if (!response.ok) {
    await response.body?.cancel().catch(() => {})
    throw failure(statusCause(response.status))
  }
  const result = await response.json().catch(() => null)
  if (!result || typeof result !== 'object') throw failure('agent_error')
  if (result.error) throw failure(statusCause(result.error.code))
  return result as Record<string, unknown>
}

export async function checkOpenRouter(options?: AgentCommandOptions): Promise<AgentStatus> {
  const status = { agent: 'openrouter' as const, available: true }
  try {
    const result = await request(apiKey(options), 'key', AbortSignal.timeout(MODEL_TIMEOUT_MS))
    if (!result.data) throw failure('agent_error')
    return { ...status, loggedIn: true }
  } catch (error) {
    return { ...status, loggedIn: false, error: error instanceof AgentFailure ? error.agentError : failure('agent_error').agentError }
  }
}

export async function listOpenRouterModels(options?: AgentCommandOptions): Promise<AgentModel[]> {
  const key = apiKey(options)
  const models = new Map([[FREE_ROUTER, defaultModel]])
  const result = await request(key, 'models', AbortSignal.timeout(options?.modelTimeoutMs ?? MODEL_TIMEOUT_MS))
    .catch(() => undefined)
  for (const item of entriesOf(result?.data)) {
    const { id, name, supported_parameters: params, pricing } = item
    if (!freeModel(id) || models.has(id) || !Array.isArray(params) || !params.includes('tools')) continue
    if (!pricing || typeof pricing !== 'object' || !('prompt' in pricing) || !('completion' in pricing)) continue
    if (!Object.values(pricing).every(price => price === 0 || (typeof price === 'string' && /^0(?:\.0+)?$/.test(price)))) continue
    for (const model of readModel(id, name, { efforts: [], isDefault: false, isOld: false })) models.set(id, model)
  }
  return [...models.values()]
}
