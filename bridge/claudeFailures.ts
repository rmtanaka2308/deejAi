import { causeFromHttpStatus, classifyAgentErrorText, failureError, resetTime, type Failure, type FailureCause } from './errors.ts'
import type { AgentError } from './types.ts'

type Message = Record<string, unknown>

// The categories that name one cause by themselves: SDKAssistantMessageError in
// https://code.claude.com/docs/en/agent-sdk/typescript#sdkassistantmessage
const CAUSES = new Map<unknown, FailureCause>([
  ['authentication_failed', 'not_logged_in'],
  ['account_on_hold', 'account_blocked'],
  ['oauth_org_not_allowed', 'account_blocked'],
  ['billing_error', 'out_of_credit'],
  ['model_not_found', 'model_refused'],
])
// With these, whether a reply came, and its status, says more.
const VAGUE = new Set<unknown>([undefined, 'unknown', 'server_error', 'overloaded'])

// Explains why Claude Code failed, from what it reported along the turn.
export function createClaudeFailures() {
  // The plan's last refusal. It outlives the turn, because the event is sent only when the limit changes.
  let refusal: Message | null = null
  let refusedInThisTurn = false
  let category: unknown
  let noReply = false
  const warned = new Set<string>()

  // Null when the plan does not explain it: the service refuses too many requests for other reasons too.
  const planFailure = (): Failure | null => {
    if (!refusal) return null
    const { errorCode, resetsAt } = refusal
    const over = typeof resetsAt === 'number' && resetsAt * 1000 <= Date.now()
    if (over && !refusedInThisTurn) return null
    if (errorCode === 'credits_required') return { cause: 'out_of_credit' }
    return { cause: 'usage_limit_reached', resetsAt: resetTime(resetsAt) }
  }

  const explain = (error: unknown, status: unknown): Failure => {
    if (error === 'rate_limit') return planFailure() ?? { cause: 'service_unavailable' }
    if (!VAGUE.has(error)) return { cause: CAUSES.get(error) ?? 'agent_error' }
    if (noReply && status == null) return { cause: 'no_connection' }
    if (error === 'server_error' || error === 'overloaded') return { cause: 'service_unavailable' }
    return { cause: causeFromHttpStatus(status) }
  }

  return {
    startTurn() {
      refusedInThisTurn = false
      category = undefined
      noReply = false
    },

    // Returns a warning when a limit is close to its end, once for each limit. A refusal is not a failure
    // yet, because the account's credit may cover the request.
    onRateLimit(message: Message): { resetsAt?: string } | null {
      const info = (message.rate_limit_info ?? {}) as Message
      refusedInThisTurn = info.status === 'rejected'
      refusal = refusedInThisTurn ? info : null
      const limit = `${info.rateLimitType} ${info.resetsAt}`
      if (info.status !== 'allowed_warning' || warned.has(limit)) return null
      warned.add(limit)
      return { resetsAt: resetTime(info.resetsAt) }
    },

    onAssistant(message: Message) {
      category = message.error
      if (category === undefined) noReply = false
    },

    // https://code.claude.com/docs/en/headless#handle-api-retries
    onRetry(message: Message): Failure {
      noReply = message.error_status === null
      const limit = message.usage_limit as Message | undefined
      if (limit) return { cause: 'usage_limit_reached', resetsAt: resetTime(limit.resets_at) }
      return explain(message.error, message.error_status)
    },

    onFailedResult(message: Message): AgentError {
      if (message.terminal_reason === 'prompt_too_long') return failureError('claude', { cause: 'conversation_too_long' })
      const status = message.api_error_status
      // error_* results describe the failure in `errors`; the partial answer says nothing about it.
      const text = Array.isArray(message.errors) ? message.errors.join('\n') : String(message.result ?? '')
      const fromText = classifyAgentErrorText('claude', text)
      const limitOnlyInText = category === 'rate_limit' && !planFailure() && fromText.code === 'usage_limit_reached'
      const noField = category === undefined && status == null && !noReply
      return limitOnlyInText || noField ? fromText : failureError('claude', explain(category, status))
    },
  }
}
