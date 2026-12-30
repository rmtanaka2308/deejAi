// What the settings and the guide to install the AI know about each agent. The commands were checked on 2026-12-27, and
// their sources are in docs/design/configuracoes.md. The app shows and copies them, and never runs one.
import { createContext } from 'react'
import type { ChatAgent, ChatAgentKind, ChatSystem } from '../contract.generated'
import { agentNames } from './texts'

export type SetupStep = 'missing' | 'login' | 'checking' | 'ready' | 'outdated' | 'error' | 'locked'

/** Known only by the code. A cause without one, or that is not here, shows the texts that came with it. */
export function stepOf(status?: ChatAgent): SetupStep {
  if (status?.ready) return 'ready'
  if (!status?.problem) return 'checking'
  switch (status.problem.code) {
    case 'agent_not_installed': return 'missing'
    case 'not_logged_in': return 'login'
    case 'agent_outdated': return 'outdated'
    case 'agent_not_released': return 'locked'
    default: return 'error'
  }
}
export const isKnown = (status: ChatAgent) => stepOf(status) !== 'checking'

/** In a few words, for the settings. */
export function stateText(status: ChatAgent) {
  const step = stepOf(status)
  if (status.agent === 'openrouter') {
    if (step === 'ready') return 'Pronto'
    if (step === 'checking') return 'Verificando…'
    if (step === 'locked') return 'Ainda não liberado no deejAi'
    if (step === 'login') return 'Falta OPENROUTER_API_KEY'
    return status.problem?.code === 'agent_not_responding' ? 'Não respondeu' : 'Precisa de atenção'
  }
  if (step === 'error') return status.problem?.code === 'agent_not_responding' ? 'Não respondeu' : 'Precisa de atenção'
  return {
    ready: 'Pronto', missing: 'Não instalado', login: 'Falta entrar na conta', checking: 'Verificando…',
    outdated: 'Versão antiga', locked: 'Ainda não liberado no deejAi',
  }[step]
}
export const solutions: Partial<Record<SetupStep, string>> = { missing: 'Instalar', login: 'Entrar', outdated: 'Resolver', error: 'Resolver' }
export function solutionText(status: ChatAgent) {
  const step = stepOf(status)
  if (status.agent === 'openrouter') {
    if (step === 'ready' || step === 'checking' || step === 'locked') return undefined
    return step === 'login' ? 'Configurar' : 'Resolver'
  }
  return solutions[step]
}

export type CliGuide = {
  account: string, short: string, program: string, help: string, login: string, update: string
  /** What the installer writes at the end. */
  success: string
} & Record<ChatSystem, {
  install: string
  /** The one that enters the account when the Terminal does not find the program. */
  path: string
}>
export type EnvGuide = {
  account: string, short: string, envVar: string
  example: Record<ChatSystem, string>
}
export type Guide = CliGuide | EnvGuide
export const isEnvGuide = (guide: Guide): guide is EnvGuide => 'envVar' in guide
export const guides: Record<ChatAgentKind, Guide> = {
  claude: {
    account: 'Precisa de um plano pago do Claude.', short: 'Plano pago do Claude', program: 'claude',
    help: 'https://code.claude.com/docs/en/troubleshoot-install', success: 'successfully installed',
    login: 'claude auth login', update: 'claude update',
    windows: { install: 'irm https://claude.ai/install.ps1 | iex', path: '& "$HOME\\.local\\bin\\claude.exe" auth login' },
    linux: { install: 'curl -fsSL https://claude.ai/install.sh | bash', path: '~/.local/bin/claude auth login' },
  },
  codex: {
    account: 'Usa a sua conta do ChatGPT.', short: 'Conta do ChatGPT', program: 'codex',
    help: 'https://learn.chatgpt.com/docs/codex/cli', success: 'installed successfully',
    login: 'codex login', update: 'codex update',
    windows: {
      install: 'powershell -ExecutionPolicy ByPass -c "irm https://chatgpt.com/codex/install.ps1 | iex"',
      path: '& "$env:LOCALAPPDATA\\Programs\\OpenAI\\Codex\\bin\\codex.exe" login',
    },
    linux: { install: 'curl -fsSL https://chatgpt.com/codex/install.sh | sh', path: '~/.local/bin/codex login' },
  },
  openrouter: {
    account: 'Conta padrão única com modelos gratuitos (:free) e ferramentas.',
    short: 'Modelos grátis via API',
    envVar: 'OPENROUTER_API_KEY',
    example: {
      windows: '$env:OPENROUTER_API_KEY = [System.Net.NetworkCredential]::new("", (Read-Host -AsSecureString)).Password',
      linux: 'read -rs OPENROUTER_API_KEY && export OPENROUTER_API_KEY',
    },
  },
}

/** What the step says when the person checked and nothing changed. The other steps already show the reason. */
export function missedText(agent: ChatAgentKind, step: SetupStep) {
  if (agent === 'openrouter') {
    if (step === 'login' || step === 'missing' || step === 'outdated')
      return 'OPENROUTER_API_KEY ainda não foi encontrada ou aceita. Defina a variável de ambiente antes de iniciar o deejAi e reinicie o app.'
    return 'Nada mudou ainda.'
  }
  if (step === 'missing') return `Não encontramos o ${agentNames[agent]}. Espere o Terminal terminar e verifique de novo.`
  if (step === 'login') return 'Ainda falta entrar na conta. Termine no navegador e verifique de novo.'
  if (step === 'outdated') return `O ${agentNames[agent]} ainda é o antigo. Espere o Terminal terminar e verifique de novo.`
  return 'Nada mudou ainda.'
}

/**
 * Tells whether the command was copied. The page of the app on Linux has no clipboard of its own, and there copies what
 * is selected.
 */
export async function copyText(text: string, shown: Element) {
  if (navigator.clipboard) try {
    await navigator.clipboard.writeText(text)
    return true
  } catch { /* Not allowed. The other way may be. */ }
  getSelection()?.selectAllChildren(shown)
  if (!document.execCommand('copy')) return false
  getSelection()?.removeAllRanges()
  return true
}

/** The button of the header (room/Header.tsx) opens the window that belongs to ChatDock. */
export const SettingsButton = createContext<{ isOpen: boolean, open: () => void } | undefined>(undefined)
