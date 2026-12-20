import type {
  AgentCommandOptions,
  AgentKind,
  AgentSession,
  AgentStatus,
  BridgeSessionOptions,
  LaunchSpec,
  McpServerTarget,
} from './types.ts'

export type * from './types.ts'

export async function checkAgentStatus(
  _agent: AgentKind,
  _options?: AgentCommandOptions,
): Promise<AgentStatus> {
  throw new Error('Not implemented yet (F1-23)')
}

export function buildAgentLaunchSpec(
  _agent: AgentKind,
  _mcp: McpServerTarget,
  _options?: AgentCommandOptions & { cwd?: string; mcpConfigPath?: string },
): LaunchSpec {
  throw new Error('Not implemented yet (F1-23)')
}

export async function startAgentSession(_options: BridgeSessionOptions): Promise<AgentSession> {
  throw new Error('Not implemented yet (F1-23)')
}
