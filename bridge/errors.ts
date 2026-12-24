import type { AgentError, AgentKind } from './types.ts'

export function agentNotInstalledError(agent: AgentKind): AgentError {
  if (agent === 'claude') {
    return {
      code: 'agent_not_installed',
      message: 'O Claude Code não está instalado neste computador.',
      hint: 'Instale o Claude Code da Anthropic, faça login com "claude auth login" e tente de novo.',
    }
  }
  return {
    code: 'agent_not_installed',
    message: 'O Codex não está instalado neste computador.',
    hint: 'Instale o Codex da OpenAI, entre na sua conta com "codex login" e tente de novo.',
  }
}

export function codexNotReleasedError(): AgentError {
  return {
    code: 'agent_not_released',
    message: 'O Codex ainda não foi liberado no deejAi.',
    hint: 'Ele aguarda a conferência manual de isolamento neste computador para garantir que não acesse arquivos nem o terminal.',
  }
}

export function windowsCmdShimError(agent: AgentKind): AgentError {
  const name = agent === 'claude' ? 'Claude Code' : 'Codex'
  return {
    code: 'windows_cmd_unsupported',
    message: `O ${name} encontrado neste computador usa um atalho .cmd do Windows, que o deejAi não executa por segurança (sem shell).`,
    hint: `Instale a versão nativa (.exe) do ${name} ou aponte diretamente para o arquivo .exe.`,
  }
}

export function agentOutdatedError(agent: AgentKind, minVersion: string): AgentError {
  const name = agent === 'claude' ? 'Claude Code' : 'Codex'
  return {
    code: 'agent_outdated',
    message: `O ${name} deste computador é uma versão antiga, que ainda não funciona com o deejAi.`,
    hint: `Atualize o ${name} para a versão ${minVersion} ou mais nova e tente de novo.`,
  }
}

export function agentNotRespondingError(agent: AgentKind): AgentError {
  const name = agent === 'claude' ? 'Claude Code' : 'Codex'
  return {
    code: 'agent_not_responding',
    message: `O ${name} demorou demais para responder.`,
    hint: 'Tente de novo. Logo depois de instalar ou atualizar, o antivírus pode segurar o programa por alguns segundos.',
  }
}

export function windowsShellMissingError(): AgentError {
  return {
    code: 'windows_shell_missing',
    message: 'O Claude Code precisa do Git para Windows ou do PowerShell, e não encontrou nenhum dos dois.',
    hint: 'Instale o Git para Windows (git-scm.com), abra o deejAi de novo e tente outra vez.',
  }
}

export function isolationFailedError(agent: AgentKind): AgentError {
  const name = agent === 'claude' ? 'Claude Code' : 'Codex'
  return {
    code: 'isolation_blocked',
    message: `O deejAi encerrou a conversa porque não conseguiu confirmar que o ${name} usa só as ferramentas do app.`,
    hint: `Atualize o ${name} e abra uma conversa nova. Se continuar, veja se há alguma extensão ou regra da empresa ligada nele.`,
  }
}

export function bridgeCrashedError(): AgentError {
  return {
    code: 'bridge_crashed',
    message: 'A ponte de agentes parou de funcionar inesperadamente. O som continua tocando normalmente.',
    hint: 'Você pode reiniciar a ponte para voltar a usar o chat com a IA.',
  }
}

export function notLoggedInError(agent: AgentKind): AgentError {
  if (agent === 'claude') {
    return {
      code: 'not_logged_in',
      message: 'Você ainda não entrou na sua conta do Claude Code.',
      hint: 'Abra o terminal, rode "claude auth login" para entrar na sua assinatura e tente de novo.',
    }
  }
  return {
    code: 'not_logged_in',
    message: 'Você ainda não entrou na sua conta do Codex.',
    hint: 'Abra o terminal, rode "codex login" (ou entre com ChatGPT) e tente de novo.',
  }
}

export function outOfCreditError(agent: AgentKind): AgentError {
  if (agent === 'claude') {
    return {
      code: 'out_of_credit',
      message: 'Acabou o crédito ou o limite de uso da sua conta do Claude Code.',
      hint: 'O deejAi usa o mesmo limite da sua assinatura Claude. Abra o Claude Code e digite /usage para ver quando ele volta.',
    }
  }
  return {
    code: 'out_of_credit',
    message: 'Acabou o crédito ou o limite de uso da sua conta do Codex.',
    hint: 'Confira o limite da sua conta OpenAI/ChatGPT antes de tentar de novo.',
  }
}

export function classifyAgentErrorText(agent: AgentKind, rawText: string): AgentError {
  // https://code.claude.com/docs/en/troubleshoot-install
  if (/requires either git for windows/i.test(rawText)) return windowsShellMissingError()
  // Claude Code uses this phrase for a server-side throttle that has nothing to do with the plan.
  const text = rawText.toLowerCase().replace('not your usage limit', '')
  if (
    /credit|insufficient_quota|usage limit|hit your .*(limit|budget)|quota exceeded|out of credits|billing|rate.?limit|limit reached/.test(
      text,
    )
  ) {
    return outOfCreditError(agent)
  }
  if (
    /not logged in|login required|login expired|run \/login|failed to authenticate|unauthenticated|unauthorized|auth login|codex login|sign in|authentication/.test(
      text,
    )
  ) {
    return notLoggedInError(agent)
  }
  return {
    code: 'agent_error',
    message:
      agent === 'claude'
        ? 'O Claude Code encontrou um erro ao responder.'
        : 'O Codex encontrou um erro ao responder.',
    hint: 'Tente enviar o pedido novamente. Se continuar, confira a conexão e a conta do agente.',
  }
}
