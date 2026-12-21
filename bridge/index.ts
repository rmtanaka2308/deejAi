import {
  buildClaudeLaunchSpec,
  checkClaudeStatus,
  startClaudeSession,
} from './claudeAdapter.ts'
import {
  buildCodexLaunchSpec,
  checkCodexStatus,
  startCodexSession,
} from './codexAdapter.ts'
import type {
  AgentCommandOptions,
  AgentKind,
  AgentSession,
  AgentStatus,
  BridgeSessionOptions,
  LaunchSpec,
  McpServerTarget,
} from './types.ts'

export { buildChildEnv, isWindowsBatchShim } from './isolation.ts'
export { DEFAULT_CODEX_MCP_APPROVAL_METHODS, decideCodexServerRequest } from './codexAdapter.ts'
export type * from './types.ts'

// Codex stays locked until the manual PC isolation check passes and the project owner approves it.
export function isAgentReleased(agent: AgentKind): boolean {
  return agent === 'claude'
}

export async function checkAgentStatus(
  agent: AgentKind,
  options?: AgentCommandOptions,
): Promise<AgentStatus> {
  if (agent === 'claude') return checkClaudeStatus(options)
  return checkCodexStatus(options)
}

export function buildAgentLaunchSpec(
  agent: AgentKind,
  mcp: McpServerTarget,
  options?: AgentCommandOptions & { cwd?: string; mcpConfigPath?: string },
): LaunchSpec {
  if (agent === 'claude') return buildClaudeLaunchSpec(mcp, options)
  return buildCodexLaunchSpec(mcp, options)
}

export async function startAgentSession(options: BridgeSessionOptions): Promise<AgentSession> {
  if (options.agent === 'claude') return startClaudeSession(options)
  return startCodexSession(options)
}
