import { randomUUID } from 'node:crypto'
import type { ChildProcess } from 'node:child_process'
import { AgentFailure, choiceRefusedError, failureError, modelNotChangedError, type FailureCause } from './errors.ts'
import { checkChoice, MODEL_SWITCH_TIMEOUT_MS } from './models.ts'
import type { ModelChoice } from './types.ts'

type Message = Record<string, unknown>
// 'none' when no answer came in time, or when the program ended first.
export type ControlReply = { kind: 'done'; response: unknown } | { kind: 'refused'; code: unknown } | { kind: 'none' }

// The requests that the SDK makes through the input of Claude Code. Only the SDK documents them, so any answer that is
// not the known one counts as a refusal: https://code.claude.com/docs/en/agent-sdk/typescript
export function createClaudeControl(child: ChildProcess) {
  const waiting = new Map<unknown, (reply: ControlReply) => void>()
  child.once('close', () => {
    for (const answer of [...waiting.values()]) answer({ kind: 'none' })
  })

  return {
    request(request: Message, timeoutMs: number): Promise<ControlReply> {
      if (!child.stdin || child.stdin.destroyed) return Promise.resolve({ kind: 'none' })
      const id = randomUUID()
      child.stdin.write(`${JSON.stringify({ type: 'control_request', request_id: id, request })}\n`)
      return new Promise(resolve => {
        const answer = (reply: ControlReply) => {
          clearTimeout(timer)
          waiting.delete(id)
          resolve(reply)
        }
        const timer = setTimeout(() => answer({ kind: 'none' }), timeoutMs)
        waiting.set(id, answer)
      })
    },
    onMessage(message: Message) {
      if (message.type !== 'control_response') return
      const reply = message.response as Message | null | undefined
      const answer = waiting.get(reply?.request_id)
      answer?.(reply?.subtype === 'success' ? { kind: 'done', response: reply.response } : { kind: 'refused', code: reply?.error_code })
    },
  }
}

// Which model and effort the conversation has. It begins with the defaults, and nothing is sent while they do not
// change. A model may only change between two turns, because Claude Code would use it in the middle of one.
// Why Claude Code refused a model, seen in 2.1.358. The oldest version that the bridge takes gives no code, and
// 'check_failed' does not say what failed.
const REFUSALS = new Map<unknown, FailureCause>([
  ['not_found', 'model_refused'],
  ['check_rejected', 'model_refused'],
  ['check_unreachable', 'no_connection'],
  ['check_server_error', 'service_unavailable'],
])

export function createModelSwitch(control: ReturnType<typeof createClaudeControl>, timeoutMs = MODEL_SWITCH_TIMEOUT_MS) {
  let current: ModelChoice = {}
  // Refused, but Claude Code may answer that after it already changed. So the next prompt says again what it wants, also
  // when that is what was there before.
  const unsure = new Set<keyof ModelChoice>()
  const differs = (choice: ModelChoice, field: keyof ModelChoice) =>
    choice[field] !== current[field] || unsure.has(field)

  return {
    needs(choice: ModelChoice) {
      checkChoice('claude', choice)
      return differs(choice, 'model') || differs(choice, 'effort')
    },
    // `onLost` runs when nobody knows any more which model answers, so that the conversation does not go on.
    async change(choice: ModelChoice, onLost: () => void) {
      const { model, effort } = choice
      const deadline = Date.now() + timeoutMs
      const ask = async (request: Message, field: keyof ModelChoice) => {
        const reply = await control.request(request, Math.max(0, deadline - Date.now()))
        if (reply.kind === 'done') {
          current = { ...current, [field]: choice[field] }
          unsure.delete(field)
          return
        }
        // The conversation can go on with another choice.
        if (reply.kind === 'refused' && choice[field] !== undefined) {
          unsure.add(field)
          const cause = REFUSALS.get(reply.code)
          throw new AgentFailure(cause ? failureError('claude', { cause }) : choiceRefusedError(field))
        }
        onLost()
        throw new AgentFailure(modelNotChangedError())
      }
      if (differs(choice, 'model')) await ask({ subtype: 'set_model', model }, 'model')
      if (differs(choice, 'effort')) {
        await ask({ subtype: 'apply_flag_settings', settings: { effortLevel: effort ?? null } }, 'effort')
      }
    },
  }
}
