import { randomUUID } from 'node:crypto'
import type { ChildProcess } from 'node:child_process'
import { AgentFailure, failureError, modelNotChangedError } from './errors.ts'
import { checkChoice, MODEL_TIMEOUT_MS } from './models.ts'
import type { ModelChoice } from './types.ts'

type Message = Record<string, unknown>
// 'none' when no answer came in time, or when the program ended first.
export type ControlReply = { kind: 'done'; response: unknown } | { kind: 'refused' } | { kind: 'none' }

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
      answer?.(reply?.subtype === 'success' ? { kind: 'done', response: reply.response } : { kind: 'refused' })
    },
  }
}

// Which model and effort the conversation has. It begins with the defaults, and nothing is sent while they do not
// change. A model may only change between two turns, because Claude Code would use it in the middle of one.
export function createModelSwitch(control: ReturnType<typeof createClaudeControl>, timeoutMs = MODEL_TIMEOUT_MS) {
  let current: ModelChoice = {}

  return {
    needs(choice: ModelChoice) {
      checkChoice('claude', choice)
      return choice.model !== current.model || choice.effort !== current.effort
    },
    // `onLost` runs when nobody knows any more which model answers, so that the conversation does not go on.
    async change({ model, effort }: ModelChoice, onLost: () => void) {
      const deadline = Date.now() + timeoutMs
      const ask = async (request: Message, isDefault: boolean) => {
        const { kind } = await control.request(request, Math.max(0, deadline - Date.now()))
        if (kind === 'done') return
        // What was there before still counts, and the conversation can go on with another choice.
        if (kind === 'refused' && !isDefault) throw new AgentFailure(failureError('claude', { cause: 'model_refused' }))
        onLost()
        throw new AgentFailure(modelNotChangedError())
      }
      if (model !== current.model) {
        await ask({ subtype: 'set_model', model }, model === undefined)
        current = { ...current, model }
      }
      if (effort !== current.effort) {
        const settings = { effortLevel: effort ?? null }
        await ask({ subtype: 'apply_flag_settings', settings }, effort === undefined)
        current = { ...current, effort }
      }
    },
  }
}
