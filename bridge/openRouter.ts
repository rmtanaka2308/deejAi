import { AgentFailure, noConversationError } from './errors.ts'
import { AGENT_INSTRUCTIONS } from './instructions.ts'
import { assertLoopbackMcpTarget } from './isolation.ts'
import { createMcpClient } from './mcpClient.ts'
import { apiKey, failure, FREE_ROUTER, freeModel, request } from './openRouterApi.ts'
import type { AgentSession, BridgeSessionOptions } from './types.ts'

export { checkOpenRouter, listOpenRouterModels } from './openRouterApi.ts'

type Message = Record<string, unknown>
const provider = { require_parameters: true, max_price: { prompt: '0', completion: '0', request: '0' } }
const maxRounds = 16
const maxCalls = 48

function parseCall(raw: unknown, allowed: Set<string>) {
  const call = raw as { id?: unknown; type?: unknown; function?: { name?: unknown; arguments?: unknown } }
  const name = call?.function?.name
  const args = call?.function?.arguments
  if (!call || call.type !== 'function' || typeof name !== 'string' || !allowed.has(name) ||
      typeof call.id !== 'string' || !call.id || typeof args !== 'string') throw failure('agent_error')
  const input: unknown = JSON.parse(args)
  if (!input || typeof input !== 'object' || Array.isArray(input)) throw failure('agent_error')
  return { id: call.id, name, input, wire: { id: call.id, type: 'function', function: { name, arguments: args } } }
}

function firstChoice(data: Message) {
  const choice = Array.isArray(data.choices) && data.choices[0]
  if (choice?.finish_reason === 'length') throw failure('conversation_too_long')
  if (!choice?.message || choice.error || !['stop', 'tool_calls'].includes(choice.finish_reason)) throw failure('agent_error')
  if (choice.finish_reason === 'tool_calls' && !choice.message.tool_calls?.length) throw failure('agent_error')
  return choice.message as Message
}

export async function startOpenRouter(options: BridgeSessionOptions): Promise<AgentSession> {
  const key = apiKey(options)
  const mcp = createMcpClient(assertLoopbackMcpTarget(options.mcp))
  const tools = (await mcp.listTools()).map(({ name, description, inputSchema }) => ({
    type: 'function', function: { name, description, parameters: inputSchema },
  }))
  const allowed = new Set(tools.map(tool => tool.function.name))
  const history: Message[] = [{ role: 'system', content: AGENT_INSTRUCTIONS }]
  const emit = options.onEvent
  let active: AbortController | undefined
  let stopped = false

  async function turn(prompt: string, model: string, signal: AbortSignal) {
    const messages = [...history, { role: 'user', content: prompt }]
    const ids = new Set<string>()
    for (let round = 0; round < maxRounds; round++) {
      const ask = () => request(key, 'chat/completions', AbortSignal.any([signal, AbortSignal.timeout(90000)]),
        { model, provider, messages, ...(tools.length ? { tools } : {}) })
      let data: Message
      try {
        data = await ask()
      } catch (error) {
        // Only repeat the unanswered inference. Never restart a turn that already changed the draft.
        if (signal.aborted || model === FREE_ROUTER || round + 1 === maxRounds || !(error instanceof AgentFailure) ||
            !['service_unavailable', 'model_refused', 'usage_limit_reached'].includes(error.agentError.code)) throw error
        model = FREE_ROUTER
        emit({ type: 'retrying', cause: error.agentError.code, message: 'Tentando outro modelo gratuito do OpenRouter.' })
        round++
        data = await ask()
      }
      signal.throwIfAborted()
      const message = firstChoice(data)
      const text = typeof message.content === 'string' ? message.content : ''
      if (!message.tool_calls || (Array.isArray(message.tool_calls) && !message.tool_calls.length)) {
        if (!text.trim()) throw failure('agent_error')
        // Keep completed turns only. The next request can ask MCP for the live state of the project.
        history.push({ role: 'user', content: prompt }, { role: 'assistant', content: text })
        if (history.length > 41) history.splice(1, 2)
        return text
      }
      if (!Array.isArray(message.tool_calls) || ids.size + message.tool_calls.length > maxCalls ||
          round + 1 === maxRounds) throw failure('agent_error')
      const calls = message.tool_calls.map(raw => parseCall(raw, allowed))
      for (const { id } of calls) {
        if (ids.has(id)) throw failure('agent_error')
        ids.add(id)
      }
      messages.push({ role: 'assistant', content: text || null, tool_calls: calls.map(call => call.wire) })
      for (const { id, name, input } of calls) {
        signal.throwIfAborted()
        emit({ type: 'tool_call', id, name, input })
        const result = await mcp.callTool(name, input, signal)
        signal.throwIfAborted()
        emit({ type: 'tool_result', id, name, output: result.content, isError: result.isError })
        const content = result.content.filter(item => item.type === 'text' && typeof item.text === 'string')
        messages.push({ role: 'tool', tool_call_id: id, content: JSON.stringify({ content, isError: result.isError }) })
      }
    }
    throw failure('agent_error')
  }

  return {
    agent: 'openrouter',
    launchSpec: { agent: 'openrouter', command: '', args: [], cwd: '' },
    async sendPrompt(prompt, choice = {}) {
      if (stopped) throw new AgentFailure(noConversationError())
      if (active) throw failure('agent_error')
      const model = choice.model ?? FREE_ROUTER
      if (!freeModel(model) || choice.effort !== undefined) throw failure('model_refused')
      const controller = new AbortController()
      active = controller
      // The host acknowledges the prompt separately from the eventual turn result.
      void turn(prompt, model, controller.signal).then(text => {
        if (active !== controller) return
        active = undefined
        emit({ type: 'text_delta', text })
        emit({ type: 'turn_completed', text })
      }, error => {
        if (active !== controller) return
        active = undefined
        emit({ type: 'error', error: error instanceof AgentFailure ? error.agentError : failure('agent_error').agentError })
      })
    },
    async interrupt() {
      if (!active) return
      active.abort()
      active = undefined
      emit({ type: 'turn_completed', text: '', interrupted: true })
    },
    async stop() {
      if (stopped) return
      stopped = true
      active?.abort()
      active = undefined
      history.length = 0
      emit({ type: 'stopped', reason: 'requested' })
    },
  }
}
