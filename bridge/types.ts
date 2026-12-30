export type LocalAgent = 'claude' | 'codex'
export type AgentKind = LocalAgent | 'openrouter'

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
  | 'account_folder_missing'
  | 'account_blocked'
  // The plan's own limit, which comes back by itself; out_of_credit needs the person to act.
  | 'usage_limit_reached'
  | 'out_of_credit'
  | 'no_connection'
  | 'service_unavailable'
  | 'conversation_too_long'
  // The account or the program does not take the chosen model. The conversation goes on with another.
  | 'model_refused'
  | 'isolation_rejected'
  | 'isolation_blocked'
  | 'bridge_crashed'
  | 'bridge_not_contained'
  | 'agent_error'

export type AgentError = {
  code: AgentErrorCode
  message: string
  hint: string
  // When the plan's limit comes back, in ISO 8601 and UTC. Missing when the agent did not say.
  resetsAt?: string
}

export type AgentStatus = {
  agent: AgentKind
  available: boolean
  loggedIn: boolean
  error?: AgentError
}

// From the least to the most. A level with another name is not offered.
export type Effort = 'low' | 'medium' | 'high' | 'xhigh' | 'max'

export type AgentModel = {
  id: string
  name: string
  efforts: Effort[]
  isDefault: boolean
  isOld: boolean
}

// Without a model, the default of the agent. Without an effort, the default of the model.
export type ModelChoice = {
  model?: string
  effort?: Effort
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
  // The agent will try again by itself, so nothing has failed yet. The turn still ends as usual.
  | { type: 'retrying'; cause: AgentErrorCode; message: string; resetsAt?: string }
  // The plan's limit is close to its end. The answer goes on.
  | { type: 'usage_warning'; message: string; resetsAt?: string }
  | { type: 'stopped'; reason: 'requested' | 'exited' | 'crashed' }

export type LaunchSpec = {
  agent: AgentKind
  command: string
  args: string[]
  cwd: string
  mcpConfigPath?: string
  mcpConfig?: Record<string, unknown>
  systemPromptPath?: string
  threadStartParams?: Record<string, unknown>
}

export type AgentCommandOptions = {
  command?: string
  commandArgsPrefix?: string[]
  // Folder for a non-default account (CLAUDE_CONFIG_DIR for Claude, CODEX_HOME for Codex).
  // When absent, the child process inherits the app's startup environment.
  configDir?: string
  env?: Record<string, string | undefined>
  // Codex stays locked until the manual PC isolation check passes.
  allowUnverifiedCodex?: boolean
  // How long the agent may take to say its version.
  versionCheckTimeoutMs?: number
  // How long the agent may take to say its models, or to change to another one.
  modelTimeoutMs?: number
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
  // The choice counts for this prompt only. When the agent refuses it, the prompt is not sent.
  sendPrompt(prompt: string, choice?: ModelChoice): Promise<void>
  interrupt(): Promise<void>
  stop(): Promise<void>
}
