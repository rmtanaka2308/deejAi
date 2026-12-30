import { accessSync, closeSync, constants, existsSync, openSync, readFileSync, readSync, realpathSync, statSync } from 'node:fs'
import { createRequire } from 'node:module'
import { dirname, isAbsolute, join } from 'node:path'
import { agentNotInstalledError, windowsCmdShimError } from './errors.ts'
import { isWindowsBatchShim } from './isolation.ts'
import type { AgentCommandOptions, AgentError, LocalAgent as AgentKind } from './types.ts'

export const VERSION_CHECK_TIMEOUT_MS = 10_000

export const MIN_VERSIONS: Record<AgentKind, string> = {
  // First with --permission-prompts: https://code.claude.com/docs/en/cli-reference
  claude: '2.1.259',
  // The version isolatedDynamicTools was checked in.
  codex: '0.180.0',
}

// A version in an unknown format passes: the isolation is still confirmed before the first answer.
export function isOutdated(agent: AgentKind, version: string | undefined): boolean {
  const parse = (text = '') => /^(\d+)\.(\d+)\.(\d+)/.exec(text)?.slice(1).map(Number)
  const found = parse(version)
  if (!found) return false
  const minimum = parse(MIN_VERSIONS[agent]) ?? []
  const different = found.findIndex((part, index) => part !== minimum[index])
  return different >= 0 && found[different] < minimum[different]
}

const triple = process.arch === 'arm64' ? 'aarch64-pc-windows-msvc' : 'x86_64-pc-windows-msvc'

// What each npm package runs, and the package for this platform that holds the real program.
const PACKAGES = {
  claude: {
    name: '@anthropic-ai/claude-code',
    entry: 'bin/claude.exe',
    platform: `@anthropic-ai/claude-code-win32-${process.arch}`,
    platformName: `@anthropic-ai/claude-code-win32-${process.arch}`,
    programs: ['claude.exe'],
  },
  // https://github.com/openai/codex/blob/rust-v0.180.0/codex-cli/bin/codex.js
  codex: {
    name: '@openai/codex',
    entry: 'bin/codex.js',
    platform: `@openai/codex-win32-${process.arch}`,
    // Installed under an npm alias, so its own manifest keeps the main name.
    platformName: '@openai/codex',
    // The second one is from older versions, which are found only to be told to update.
    programs: [`vendor/${triple}/bin/codex.exe`, `vendor/${triple}/codex/codex.exe`],
  },
}

// npm leaves a text file named claude.exe when it skips the install script, so the name is not enough.
function isWindowsProgram(path: string): boolean {
  let file: number | undefined
  try {
    file = openSync(path, 'r')
    const header = new Uint8Array(2)
    return readSync(file, header, 0, 2, 0) === 2 && header[0] === 0x4d && header[1] === 0x5a
  } catch {
    return false
  } finally {
    if (file !== undefined) closeSync(file)
  }
}

function packageName(root: string): unknown {
  try {
    return (JSON.parse(readFileSync(join(root, 'package.json'), 'utf8')) as { name?: unknown }).name
  } catch {
    return undefined
  }
}

function findPlatformProgram(agent: AgentKind, packageRoot: string): string | undefined {
  const { platform, platformName, programs } = PACKAGES[agent]
  try {
    // Same lookup the packages do; the real path matters because pnpm links them from its store.
    const from = createRequire(join(realpathSync(packageRoot), 'package.json'))
    const root = dirname(from.resolve(`${platform}/package.json`))
    if (packageName(root) !== platformName) return undefined
    return programs.map(program => join(root, program)).find(isWindowsProgram)
  } catch {
    return undefined
  }
}

// Reads the launcher that npm or pnpm wrote, without running it, and accepts only the agent's own
// package: https://github.com/npm/cmd-shim and https://github.com/pnpm/cmd-shim
function followLauncher(agent: AgentKind, launcher: string): string | undefined {
  let text: string
  try {
    text = readFileSync(launcher, 'utf8')
  } catch {
    return undefined
  }
  const { name, entry } = PACKAGES[agent]
  for (const [, target] of text.matchAll(/"%(?:~dp0|dp0%)\\([^"%\r\n]+)"/g)) {
    const relative = target.replaceAll('\\', '/')
    if (!`/${relative}`.endsWith(`/node_modules/${name}/${entry}`)) continue
    const program = join(dirname(launcher), relative)
    const packageRoot = dirname(dirname(program))
    if (packageName(packageRoot) !== name) continue
    return isWindowsProgram(program) ? program : findPlatformProgram(agent, packageRoot)
  }
  return undefined
}

function isExecutable(path: string): boolean {
  try {
    accessSync(path, constants.X_OK)
    return statSync(path).isFile()
  } catch {
    return false
  }
}

// An app opened from the menu may not have ~/.local/bin in its PATH, and both installers use it. The full path is
// what runs, so that a relative entry of the PATH never runs whatever sits in the current folder.
function findOnUnix(agent: AgentKind, env: Record<string, string | undefined>): { command: string } | { error: AgentError } {
  const folders = [...(env.PATH ?? '').split(':'), join(env.HOME ?? '', '.local', 'bin')]
  const program = folders.filter(isAbsolute).map(folder => join(folder, agent)).find(isExecutable)
  return program ? { command: program } : { error: agentNotInstalledError(agent) }
}

// Where the installer of each agent puts it. The PATH that the app got when it opened does not have a folder created
// later.
function installerFolder(agent: AgentKind, env: Record<string, string | undefined>): string | undefined {
  const base = agent === 'claude' ? env.USERPROFILE : env.LOCALAPPDATA
  if (!base || !isAbsolute(base)) return undefined
  return agent === 'claude' ? join(base, '.local', 'bin') : join(base, 'Programs', 'OpenAI', 'Codex', 'bin')
}

// WinGet needs nothing special: it puts an .exe in a folder of the PATH.
export function findAgentProgram(
  agent: AgentKind,
  env: Record<string, string | undefined>,
  platform: string = process.platform,
): { command: string } | { error: AgentError } {
  if (platform !== 'win32') return findOnUnix(agent, env)
  const pathKey = 'PATH' in env ? 'PATH' : Object.keys(env).find(key => key.toUpperCase() === 'PATH')
  let refused = false
  for (const entry of (env[pathKey ?? ''] ?? '').split(';')) {
    const dir = entry.trim().replace(/^"|"$/g, '')
    // A relative entry would run whatever sits in the current folder.
    if (!isAbsolute(dir)) continue
    const exe = join(dir, `${agent}.exe`)
    if (isWindowsProgram(exe)) return { command: exe }
    const launcher = join(dir, `${agent}.cmd`)
    const program = followLauncher(agent, launcher)
    if (program) return { command: program }
    refused ||= [exe, launcher, join(dir, `${agent}.bat`)].some(existsSync)
  }
  const folder = installerFolder(agent, env)
  const installed = folder && join(folder, `${agent}.exe`)
  if (installed && isWindowsProgram(installed)) return { command: installed }
  return { error: refused ? windowsCmdShimError(agent) : agentNotInstalledError(agent) }
}

export function resolveAgentCommand(
  agent: AgentKind,
  options: AgentCommandOptions | undefined,
  env: Record<string, string | undefined>,
): { command: string } | { error: AgentError } {
  const command = options?.command
  if (command === undefined) return findAgentProgram(agent, env)
  return isWindowsBatchShim(command, env) ? { error: windowsCmdShimError(agent) } : { command }
}
