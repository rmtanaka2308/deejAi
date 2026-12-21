import { mkdtempSync, rmSync, writeFileSync } from 'node:fs'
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

export function buildChildEnv(
  overrides?: Record<string, string | undefined>,
): Record<string, string | undefined> {
  if (!overrides) return { ...process.env }
  return { ...process.env, ...overrides }
}
