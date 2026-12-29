import { spawn } from 'node:child_process'
import { createInterface } from 'node:readline'
import { endAgent } from './agentProcess.ts'
import { applyClaudeIsolationEnv } from './claudeAdapter.ts'
import { createClaudeControl } from './claudeControl.ts'
import { resolveAccountEnv } from './isolation.ts'
import { entriesOf, knownEfforts, MODEL_TIMEOUT_MS, readModel } from './models.ts'
import { resolveAgentCommand } from './program.ts'
import { createSessionFolder } from './sessionFolder.ts'
import type { AgentCommandOptions, AgentModel } from './types.ts'

// As in a conversation, but without the tools of the app and their token, because nothing is asked of the AI.
const ARGS = [
  '--print',
  '--verbose',
  '--input-format',
  'stream-json',
  '--output-format',
  'stream-json',
  '--tools',
  '',
  '--strict-mcp-config',
  '--restricted',
  '--disable-slash-commands',
  '--no-chrome',
  '--no-session-persistence',
  '--permission-mode',
  'dontAsk',
  '--permission-prompts',
  'none',
]

// The entry called "default" is not a model: it says which one of the others is. Seen in 2.1.358; `overflow`, which
// marks the old ones, is not in the documentation.
function readClaudeModels(response: unknown): AgentModel[] {
  const entries = entriesOf((response as { models?: unknown } | null | undefined)?.models)
  const usual = entries.find(entry => entry.value === 'default')?.resolvedModel
  const others = entries.filter(entry => entry.value !== 'default')
  const byDefault = others.find(entry => usual !== undefined && entry.resolvedModel === usual)
  return others.flatMap(entry =>
    readModel(entry.value, entry.displayName, {
      efforts: knownEfforts(entry.supportedEffortLevels),
      isDefault: entry === byDefault,
      isOld: entry.overflow === true,
    }),
  )
}

export async function listClaudeModels(options: AgentCommandOptions = {}): Promise<AgentModel[]> {
  const resolved = resolveAccountEnv('claude', options)
  if ('error' in resolved) return []
  const env = applyClaudeIsolationEnv(resolved.env)
  const program = resolveAgentCommand('claude', options, env)
  if ('error' in program) return []
  const folder = createSessionFolder()
  try {
    const child = spawn(program.command, [...(options.commandArgsPrefix ?? []), ...ARGS], {
      cwd: folder.cwd,
      env,
      stdio: ['pipe', 'pipe', 'ignore'],
      windowsHide: true,
    })
    // A program that does not start also closes, which is what ends the wait.
    child.on('error', () => {})
    child.stdin?.on('error', () => {})
    const control = createClaudeControl(child)
    createInterface({ input: child.stdout!, crlfDelay: Infinity }).on('line', (line: string) => {
      try {
        control.onMessage(JSON.parse(line) as Record<string, unknown>)
      } catch {
        // Not a message.
      }
    })
    const reply = await control.request({ subtype: 'initialize' }, options.modelTimeoutMs ?? MODEL_TIMEOUT_MS)
    // The answer also has the account of the person, so nothing else of it is kept.
    const models = reply.kind === 'done' ? readClaudeModels(reply.response) : []
    if (child.pid !== undefined) await endAgent(child)
    return models
  } finally {
    folder.remove()
  }
}
