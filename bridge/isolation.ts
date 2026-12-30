import { existsSync, statSync } from 'node:fs'
import { isAbsolute, join } from 'node:path'
import { accountFolderMissingError } from './errors.ts'
import type { AgentCommandOptions, AgentError, AgentKind, McpServerTarget } from './types.ts'

export type ValidatedMcpTarget = {
  url: string
  token: string
  serverName: string
}

// Hands the session token to Claude Code without writing it to a file. The name must not look like a
// credential, because Claude Code may replace those with nothing:
// https://code.claude.com/docs/en/mcp#environment-variable-expansion-in-mcp-json
export const SESSION_TOKEN_VAR = 'DEEJAI_SESSION'

export function assertLoopbackMcpTarget(mcp: McpServerTarget): ValidatedMcpTarget {
  let parsed: URL
  try {
    parsed = new URL(mcp.url)
  } catch {
    throw new Error('MCP server URL is invalid; expected local 127.0.0.1 loopback URL.')
  }
  if (parsed.protocol !== 'http:' && parsed.protocol !== 'https:') {
    throw new Error('MCP server URL must use http or https on loopback 127.0.0.1.')
  }
  if (parsed.hostname !== '127.0.0.1') {
    throw new Error(`MCP server URL must bind strictly to loopback 127.0.0.1, got ${parsed.hostname}.`)
  }
  if (!mcp.token || mcp.token.trim().length === 0) {
    throw new Error('MCP session token is required.')
  }
  const serverName = mcp.serverName ?? 'deejai'
  if (!/^[a-zA-Z0-9_-]+$/.test(serverName)) {
    throw new Error(`Invalid MCP server name: ${serverName}`)
  }
  return { url: mcp.url, token: mcp.token, serverName }
}

// How the person signs in to Claude Code: https://code.claude.com/docs/en/env-vars
// Passed along without being read or logged. Every other CLAUDE_CODE_* variable is dropped, since it
// may describe the session that started the app or switch on something the bridge keeps off.
const CLAUDE_KEPT_VARS = new Set(
  [
    'OAUTH_TOKEN',
    'OAUTH_REFRESH_TOKEN',
    'OAUTH_SCOPES',
    'API_KEY_HELPER_TTL_MS',
    'DISABLE_AUTH_REFRESH_LOCK',
    'USE_BEDROCK',
    'USE_VERTEX',
    'USE_FOUNDRY',
    'USE_MANTLE',
    'USE_ANTHROPIC_AWS',
    'USE_ANTHROPIC_GOOGLE_CLOUD',
    'SKIP_BEDROCK_AUTH',
    'SKIP_VERTEX_AUTH',
    'SKIP_FOUNDRY_AUTH',
    'SKIP_MANTLE_AUTH',
    'SKIP_ANTHROPIC_AWS_AUTH',
    'SKIP_ANTHROPIC_GOOGLE_CLOUD_AUTH',
    'SKIP_AWS_CRED_CACHE',
    'GOOGLE_CREDENTIAL_HOSTS',
    'CERT_STORE',
    'CLIENT_CERT',
    'CLIENT_KEY',
    'CLIENT_KEY_PASSPHRASE',
    // Not about signing in: where Git Bash is, for who installed it outside the usual folder.
    'GIT_BASH_PATH',
  ].map(name => `CLAUDE_CODE_${name}`),
)

function shouldStripSessionVar(key: string): boolean {
  const upper = key.toUpperCase()
  // The app itself may have been opened by a program that belongs to another session.
  if (upper === 'CLAUDECODE' || upper === SESSION_TOKEN_VAR || upper === 'OPENROUTER_API_KEY') return true
  return upper.startsWith('CLAUDE_CODE_') && !CLAUDE_KEPT_VARS.has(upper)
}

export function buildChildEnv(
  overrides?: Record<string, string | undefined>,
  baseEnv: Record<string, string | undefined> = process.env,
): Record<string, string | undefined> {
  const env: Record<string, string | undefined> = {}
  for (const [key, value] of Object.entries(baseEnv)) {
    if (shouldStripSessionVar(key)) continue
    env[key] = value
  }
  if (!overrides) return env
  for (const [key, value] of Object.entries(overrides)) {
    if (key.toUpperCase() === 'OPENROUTER_API_KEY') continue
    if (value === undefined) {
      delete env[key]
    } else {
      env[key] = value
    }
  }
  return env
}

export function accountConfigEnvVar(agent: AgentKind): 'CLAUDE_CONFIG_DIR' | 'CODEX_HOME' {
  return agent === 'claude' ? 'CLAUDE_CONFIG_DIR' : 'CODEX_HOME'
}

// Validates only that the configured folder itself is an existing directory, never reading files inside it.
export function resolveAccountEnv(
  agent: AgentKind,
  options?: AgentCommandOptions,
  baseEnv: Record<string, string | undefined> = process.env,
): { env: Record<string, string | undefined> } | { error: AgentError } {
  const configDir = options?.configDir
  if (configDir === undefined) {
    return { env: buildChildEnv(options?.env, baseEnv) }
  }
  if (typeof configDir !== 'string' || !configDir.trim() || !isAbsolute(configDir)) {
    return { error: accountFolderMissingError(agent) }
  }
  try {
    if (!statSync(configDir).isDirectory()) return { error: accountFolderMissingError(agent) }
  } catch {
    return { error: accountFolderMissingError(agent) }
  }
  const envVar = accountConfigEnvVar(agent)
  const env = buildChildEnv(options?.env, baseEnv)
  // Avoid case-variant duplicates on Windows overriding the chosen account folder.
  for (const key of Object.keys(env)) {
    if (key.toUpperCase() === envVar) delete env[key]
  }
  env[envVar] = configDir
  return { env }
}

export function isSpawnEinval(err: unknown): boolean {
  return Boolean(err && typeof err === 'object' && (err as { code?: unknown }).code === 'EINVAL')
}

export function isWindowsBatchShim(
  command: string,
  env?: Record<string, string | undefined>,
  platform: string = process.platform,
): boolean {
  const trimmed = command.trim()
  if (/\.(cmd|bat)$/i.test(trimmed)) return true
  if (platform !== 'win32') return false
  if (!trimmed || /[\\/]/.test(trimmed) || /\.[^.\\/]+$/.test(trimmed)) return false

  const rawPath = env?.PATH ?? env?.Path ?? process.env.PATH ?? process.env.Path ?? ''
  let sawBatch = false
  for (const entry of rawPath.split(';')) {
    const dir = entry.trim().replace(/^"|"$/g, '')
    if (!dir) continue
    if (existsSync(join(dir, `${trimmed}.exe`)) || existsSync(join(dir, `${trimmed}.com`))) {
      return false
    }
    if (existsSync(join(dir, `${trimmed}.cmd`)) || existsSync(join(dir, `${trimmed}.bat`))) {
      sawBatch = true
    }
  }
  return sawBatch
}
