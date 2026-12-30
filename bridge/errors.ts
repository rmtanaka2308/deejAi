import type { AgentError, AgentKind, BridgeEvent } from './types.ts'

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

export function accountFolderMissingError(agent: AgentKind): AgentError {
  const name = agent === 'claude' ? 'Claude Code' : 'Codex'
  return {
    code: 'account_folder_missing',
    message: `A pasta desta conta do ${name} não existe neste computador.`,
    hint: 'Confira o caminho nas configurações da conta ou crie a pasta antes de verificar de novo.',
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

export function noConversationError(): AgentError {
  return {
    code: 'agent_error',
    message: 'Nenhuma conversa com a IA está aberta.',
    hint: 'Comece uma conversa nova e envie o pedido de novo.',
  }
}

// Nobody knows which model would answer, so the conversation ends.
export function modelNotChangedError(): AgentError {
  return {
    code: 'model_refused',
    message: 'O Claude Code não confirmou a troca de modelo, e a conversa terminou.',
    hint: 'Envie o pedido de novo. A próxima conversa não lembra do que foi dito.',
  }
}

// Without a cause that the bridge knows. The conversation goes on.
export function choiceRefusedError(field: 'model' | 'effort'): AgentError {
  return {
    code: 'model_refused',
    message: `O Claude Code não aceitou este ${field === 'model' ? 'modelo' : 'esforço'}.`,
    hint: `Envie o pedido de novo. Se continuar, escolha outro ${field === 'model' ? 'modelo' : 'esforço'} ou volte ao padrão.`,
  }
}

export function bridgeRequestFailedError(): AgentError {
  return {
    code: 'agent_error',
    message: 'O deejAi não conseguiu falar com a IA.',
    hint: 'Tente de novo. Se continuar, feche e abra o deejAi.',
  }
}

type FailureText = { message: string; hint: string }

// Why an agent could not answer. What each one means to the person is here; which field of each program
// leads to it is in claudeFailures.ts and codexFailures.ts.
const FAILURE_TEXTS = {
  openrouter: {
    ...sharedTexts('OpenRouter', 'OpenRouter'),
    not_logged_in: {
      message: 'A chave do OpenRouter está ausente ou foi recusada.',
      hint: 'Configure OPENROUTER_API_KEY no ambiente e abra o deejAi de novo. Nunca cole a chave no chat.',
    },
    account_blocked: {
      message: 'O OpenRouter recusou o acesso da conta.',
      hint: 'Confira as permissões da chave e as configurações de privacidade no OpenRouter.',
    },
    usage_limit_reached: {
      message: 'O limite de pedidos gratuitos do OpenRouter foi atingido.',
      hint: 'Aguarde a renovação do limite ou escolha outro agente.',
    },
    out_of_credit: {
      message: 'O OpenRouter recusou o pedido gratuito.',
      hint: 'Confira as restrições da conta. O deejAi só solicita modelos gratuitos.',
    },
    agent_error: {
      message: 'O OpenRouter não concluiu o pedido.',
      hint: 'Tente um pedido mais curto ou escolha outro modelo gratuito.',
    },
  },
  claude: {
    not_logged_in: {
      message: 'Você não está conectado à sua conta do Claude.',
      hint: loginHint('claude auth login'),
    },
    account_blocked: {
      message: 'A sua conta do Claude não pode usar o Claude Code agora.',
      hint: 'Entrar de novo não resolve. Veja o motivo em claude.ai ou fale com quem cuida da conta.',
    },
    usage_limit_reached: {
      message: 'O limite de uso do seu plano do Claude acabou por enquanto.',
      hint: 'Ele volta sozinho. O deejAi usa o limite da sua assinatura; para acompanhar, abra o Claude Code e digite /usage.',
    },
    out_of_credit: {
      message: 'Falta crédito na sua conta do Claude, ou há um problema no pagamento.',
      hint: 'Esperar não resolve. Confira o pagamento na sua conta do Claude ou fale com quem cuida dela.',
    },
    ...sharedTexts('Claude Code', 'Claude'),
  },
  codex: {
    not_logged_in: {
      message: 'Você não está conectado à sua conta do Codex.',
      hint: loginHint('codex login'),
    },
    account_blocked: {
      message: 'A sua conta não pode usar o Codex agora.',
      hint: 'Entrar de novo não resolve. Veja o motivo em chatgpt.com ou fale com quem cuida da conta.',
    },
    usage_limit_reached: {
      message: 'O limite de uso do seu plano do Codex acabou por enquanto.',
      hint: 'Ele volta sozinho. O deejAi usa o limite da sua conta; acompanhe em chatgpt.com/settings/usage.',
    },
    // Codex has one value for no credit, a plan without Codex and a limit it gives no details about.
    out_of_credit: {
      message: 'A sua conta do Codex está sem crédito ou sem limite de uso.',
      hint: 'Veja o plano e o uso em chatgpt.com/settings/usage. Se a conta é de uma empresa, fale com quem cuida dela.',
    },
    ...sharedTexts('Codex', 'Codex'),
  },
}

function loginHint(command: string) {
  return `Abra o Terminal do computador, digite "${command}", aperte Enter e siga a página que abrir no navegador.`
}

function sharedTexts(program: string, service: string) {
  return {
    no_connection: {
      message: `O ${program} não conseguiu falar com o serviço pela internet.`,
      hint: 'Confira sua conexão e envie o pedido de novo.',
    },
    service_unavailable: {
      message: `O serviço do ${service} está sobrecarregado ou fora do ar.`,
      hint: 'Costuma passar em alguns minutos. Espere um pouco e envie o pedido de novo.',
    },
    conversation_too_long: {
      message: `Esta conversa ficou longa demais para o ${service}.`,
      hint: 'Comece uma conversa nova. O seu projeto continua como está.',
    },
    model_refused: {
      message: `A sua conta do ${service} não pode usar este modelo agora.`,
      hint: 'Escolha outro modelo ou volte ao padrão e envie o pedido de novo.',
    },
    agent_error: {
      message: `O ${program} parou por um motivo que o deejAi não reconheceu.`,
      hint: `Envie o pedido de novo. Se continuar, veja se o ${program} está atualizado.`,
    },
  }
}

export type FailureCause = keyof (typeof FAILURE_TEXTS)['claude']
export type Failure = { cause: FailureCause; resetsAt?: string }

export function failureError(agent: AgentKind, { cause, resetsAt }: Failure): AgentError {
  const { message, hint }: FailureText = FAILURE_TEXTS[agent][cause]
  return { code: cause, message, hint, ...(resetsAt && { resetsAt }) }
}

export function retryingEvent(agent: AgentKind, { cause, resetsAt }: Failure): BridgeEvent {
  const again = `O ${agent === 'claude' ? 'Claude Code' : 'Codex'} está tentando de novo sozinho.`
  // The text of an unknown cause says that the agent stopped, and it has not.
  const message = cause === 'agent_error' ? again : `${FAILURE_TEXTS[agent][cause].message} ${again}`
  return { type: 'retrying', cause, message, ...(resetsAt && { resetsAt }) }
}

// Only Claude Code warns; Codex gives a percentage and no warning.
export function usageWarningEvent(resetsAt?: string): BridgeEvent {
  const message = 'O limite de uso do seu plano do Claude está perto do fim.'
  return { type: 'usage_warning', message, ...(resetsAt && { resetsAt }) }
}

export function causeFromHttpStatus(status: unknown): FailureCause {
  if (status === 401) return 'not_logged_in'
  if (status === 402) return 'out_of_credit'
  if (typeof status === 'number' && (status === 429 || status >= 500)) return 'service_unavailable'
  return 'agent_error'
}

// Both agents give the reset in Unix seconds. One that has passed says nothing about when to come back.
export function resetTime(seconds: unknown): string | undefined {
  if (typeof seconds !== 'number' || !(seconds * 1000 > Date.now())) return undefined
  const date = new Date(seconds * 1000)
  return Number.isNaN(date.getTime()) ? undefined : date.toISOString()
}

// Carries what the person should read. The text of any other error stays inside the bridge, because it
// may have an account, a path or a token in it.
export class AgentFailure extends Error {
  readonly agentError: AgentError

  constructor(agentError: AgentError) {
    super(agentError.message)
    this.agentError = agentError
  }
}

// The last resort, for when Claude Code gives no field at all. The messages are the documented ones:
// https://code.claude.com/docs/en/errors and https://code.claude.com/docs/en/troubleshoot-install
export function classifyAgentErrorText(agent: AgentKind, rawText: string): AgentError {
  if (/requires either git for windows/i.test(rawText)) return windowsShellMissingError()
  // One word names a plan limit, such as session, weekly or Opus. Spend limits have longer names.
  if (/hit your [\w-]+ limit/i.test(rawText)) return failureError(agent, { cause: 'usage_limit_reached' })
  // Claude Code uses this phrase for a server-side throttle that has nothing to do with the plan.
  const text = rawText.toLowerCase().replace('not your usage limit', '')
  if (
    /credit|insufficient_quota|usage limit|hit your .*(limit|budget)|quota exceeded|out of credits|billing|rate.?limit|limit reached/.test(
      text,
    )
  ) {
    return failureError(agent, { cause: 'out_of_credit' })
  }
  if (
    /not logged in|login required|login expired|run \/login|failed to authenticate|unauthenticated|unauthorized|auth login|codex login|sign in|authentication/.test(
      text,
    )
  ) {
    return failureError(agent, { cause: 'not_logged_in' })
  }
  return failureError(agent, { cause: 'agent_error' })
}
