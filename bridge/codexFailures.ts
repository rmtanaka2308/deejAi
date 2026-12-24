import { causeFromHttpStatus, resetTime, type Failure, type FailureCause } from './errors.ts'

type LimitWindow = { usedPercent?: number; resetsAt?: number | null }
export type CodexLimits = {
  primary?: LimitWindow | null
  secondary?: LimitWindow | null
  rateLimitReachedType?: string | null
}

// What each value stands for: to_codex_protocol_error in
// https://github.com/openai/codex/blob/rust-v0.180.0/codex-rs/protocol/src/error.rs
const CAUSES = new Map<unknown, FailureCause>([
  ['contextWindowExceeded', 'conversation_too_long'],
  ['unauthorized', 'not_logged_in'],
  ['apiKeySpendLimitExceeded', 'out_of_credit'],
  ['projectSpendLimitExceeded', 'out_of_credit'],
  ['organizationSpendLimitExceeded', 'out_of_credit'],
  ['gatewaySpendLimitExceeded', 'out_of_credit'],
  ['rateLimitExceeded', 'service_unavailable'],
  ['serverOverloaded', 'service_unavailable'],
  ['flexUnavailable', 'service_unavailable'],
  ['policyCapacityUnavailable', 'service_unavailable'],
  ['internalServerError', 'service_unavailable'],
])
const CONNECTION = [
  'httpConnectionFailed',
  'responseStreamConnectionFailed',
  'responseStreamDisconnected',
  'responseTooManyFailedAttempts',
]

// usageLimitExceeded has no time and no window: Codex sends the windows right before it.
function limitFailure(limits: CodexLimits | null): Failure {
  const exhausted = [limits?.primary, limits?.secondary].filter(window => (window?.usedPercent ?? 0) >= 100)
  // The workspace_* reasons are about credit or a spend limit, which waiting does not bring back.
  if (exhausted.length === 0 || limits?.rateLimitReachedType?.startsWith('workspace_')) return { cause: 'out_of_credit' }
  // All of them have to come back. One without a time turns the result into NaN, which has no time either.
  return { cause: 'usage_limit_reached', resetsAt: resetTime(Math.max(...exhausted.map(window => window?.resetsAt ?? NaN))) }
}

export function codexFailure(info: unknown, limits: CodexLimits | null): Failure {
  if (info === 'usageLimitExceeded') return limitFailure(limits)
  if (typeof info !== 'object' || info === null) return { cause: CAUSES.get(info) ?? 'agent_error' }
  const [kind, detail] = Object.entries(info)[0] ?? []
  if (!CONNECTION.includes(String(kind))) return { cause: 'agent_error' }
  const status = (detail as { httpStatusCode?: number | null } | null)?.httpStatusCode
  return { cause: status == null ? 'no_connection' : causeFromHttpStatus(status) }
}
