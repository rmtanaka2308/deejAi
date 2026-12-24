export type AgentKind = 'claude' | 'codex'

export type McpServerTarget = {
  url: string
  token: string
  serverName?: string
}

export type AgentErrorCode =
  | 'agent_not_installed'
  | 'agent_not_released'
  | 'agent_outdated'
  | 'agent_not_responding'
  | 'windows_cmd_unsupported'
  | 'windows_shell_missing'
  | 'not_logged_in'
  | 'out_of_credit'
  | 'isolation_rejected'
  | 'isolation_blocked'
  | 'bridge_crashed'
  | 'bridge_not_contained'
  | 'agent_error'

export type AgentError = {
  code: AgentErrorCode
  message: string
  hint: string
}

export type AgentStatus = {
  agent: AgentKind
  available: boolean
  loggedIn: boolean
  error?: AgentError
}

export type BridgeEvent =
  | { type: 'status'; status: AgentStatus }
  | { type: 'text_delta'; text: string }
  | { type: 'tool_call'; id: string; name: string; input: unknown }
  | { type: 'tool_result'; id: string; name: string; output: unknown; isError?: boolean }
  | { type: 'isolation_blocked'; tool: string; reason: string }
  | { type: 'unsupported_request'; method: string; reason: string }
  | { type: 'turn_completed'; text: string; interrupted?: boolean }
  | { type: 'error'; error: AgentError }
  | { type: 'stopped'; reason: 'requested' | 'exited' | 'crashed' }

export type LaunchSpec = {
  agent: AgentKind
  command: string
  args: string[]
  cwd: string
  mcpConfigPath?: string
  mcpConfig?: Record<string, unknown>
  threadStartParams?: Record<string, unknown>
}

export type AgentCommandOptions = {
  command?: string
  commandArgsPrefix?: string[]
  env?: Record<string, string | undefined>
  // Codex stays locked until the manual PC isolation check passes.
  allowUnverifiedCodex?: boolean
  // How long the agent may take to say its version.
  versionCheckTimeoutMs?: number
}

export type BridgeSessionOptions = AgentCommandOptions & {
  agent: AgentKind
  mcp: McpServerTarget
  onEvent: (event: BridgeEvent) => void
  projectDir?: string
  // How long the agent may take to describe its tools after the first prompt.
  isolationCheckTimeoutMs?: number
}

export type AgentSession = {
  readonly agent: AgentKind
  readonly launchSpec: LaunchSpec
  sendPrompt(prompt: string): Promise<void>
  interrupt(): Promise<void>
  stop(): Promise<void>
}
