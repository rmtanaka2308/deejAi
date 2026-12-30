import {
  buildClaudeLaunchSpec,
  checkClaudeStatus,
  startClaudeSession,
} from './claudeAdapter.ts'
import { listClaudeModels } from './claudeModels.ts'
import { checkOpenRouter, listOpenRouterModels, startOpenRouter } from './openRouter.ts'
import {
  buildCodexLaunchSpec,
  checkCodexStatus,
  listCodexModels,
  startCodexSession,
} from './codexAdapter.ts'
import type {
  AgentCommandOptions,
  AgentKind,
  AgentModel,
  AgentSession,
  AgentStatus,
  BridgeSessionOptions,
  LaunchSpec,
  McpServerTarget,
} from './types.ts'

export { buildChildEnv, isWindowsBatchShim } from './isolation.ts'
export type * from './types.ts'

// Codex stays locked until the manual PC isolation check passes and the project owner approves it.
export function isAgentReleased(agent: AgentKind): boolean {
  return agent === 'claude' || agent === 'openrouter'
}

export async function checkAgentStatus(
  agent: AgentKind,
  options?: AgentCommandOptions,
): Promise<AgentStatus> {
  if (agent === 'claude') return checkClaudeStatus(options)
  if (agent === 'openrouter') return checkOpenRouter(options)
  return checkCodexStatus(options)
}

// The models that the agent offers, without a prompt. Empty when it does not say, for whatever reason: it never fails.
export async function listAgentModels(agent: AgentKind, options?: AgentCommandOptions): Promise<AgentModel[]> {
  try {
    if (agent === 'openrouter') return await listOpenRouterModels(options)
    return await (agent === 'claude' ? listClaudeModels(options) : listCodexModels(options))
  } catch {
    return []
  }
}

export function buildAgentLaunchSpec(
  agent: AgentKind,
  mcp: McpServerTarget,
  options?: AgentCommandOptions & { cwd?: string; mcpConfigPath?: string; systemPromptPath?: string },
): LaunchSpec {
  if (agent === 'claude') return buildClaudeLaunchSpec(mcp, options)
  if (agent === 'openrouter') return { agent, command: '', args: [], cwd: '' }
  return buildCodexLaunchSpec(mcp, options)
}

export async function startAgentSession(options: BridgeSessionOptions): Promise<AgentSession> {
  if (options.agent === 'claude') return startClaudeSession(options)
  if (options.agent === 'openrouter') return startOpenRouter(options)
  return startCodexSession(options)
}
