import { existsSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join, resolve } from 'node:path'
import type { McpServerTarget } from './types.ts'

export type ValidatedMcpTarget = {
  url: string
  token: string
  serverName: string
}

export type EphemeralPath = {
  path: string
  cleanup(): void
}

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

function isSameOrChildPath(candidate: string, parent: string): boolean {
  const normCandidate = resolve(candidate).toLowerCase()
  const normParent = resolve(parent).toLowerCase()
  if (normCandidate === normParent) return true
  const sep = process.platform === 'win32' ? '\\' : '/'
  const prefix = normParent.endsWith(sep) ? normParent : `${normParent}${sep}`
  return normCandidate.startsWith(prefix)
}

function safeRemoveDir(dir: string) {
  try {
    rmSync(dir, { recursive: true, force: true, maxRetries: 10, retryDelay: 50 })
  } catch {
    // Best-effort cleanup if the OS briefly holds a directory handle.
  }
}

export function createIsolatedWorkspace(prefix: string, projectDir?: string): EphemeralPath {
  const cwd = mkdtempSync(join(tmpdir(), `deejai-bridge-${prefix}-`))
  if (projectDir && isSameOrChildPath(cwd, projectDir)) {
    safeRemoveDir(cwd)
    throw new Error('Isolated bridge working directory must not reside inside the project directory.')
  }
  return {
    path: cwd,
    cleanup() {
      safeRemoveDir(cwd)
    },
  }
}

export function writeEphemeralMcpConfig(config: Record<string, unknown>): EphemeralPath {
  const dir = mkdtempSync(join(tmpdir(), 'deejai-mcp-'))
  const filePath = join(dir, 'mcp.json')
  writeFileSync(filePath, JSON.stringify(config, null, 2), 'utf8')
  return {
    path: filePath,
    cleanup() {
      safeRemoveDir(dir)
    },
  }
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

function shouldStripClaudeSessionVar(key: string): boolean {
  const upper = key.toUpperCase()
  if (upper === 'CLAUDECODE') return true
  return upper.startsWith('CLAUDE_CODE_') && !CLAUDE_KEPT_VARS.has(upper)
}

export function buildChildEnv(
  overrides?: Record<string, string | undefined>,
  baseEnv: Record<string, string | undefined> = process.env,
): Record<string, string | undefined> {
  const env: Record<string, string | undefined> = {}
  for (const [key, value] of Object.entries(baseEnv)) {
    if (shouldStripClaudeSessionVar(key)) continue
    env[key] = value
  }
  if (!overrides) return env
  for (const [key, value] of Object.entries(overrides)) {
    if (value === undefined) {
      delete env[key]
    } else {
      env[key] = value
    }
  }
  return env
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
