// Every situation of the chat with the AI as data, for the tests and for the scene page (scenes.html).
// The first ones are in docs/design/sala.html. The songs are the ones of ui/room/scenes.ts.
// The app never imports this file.
import type { ChatAgent, ChatEffort, ChatModel, ChatPiece, ChatTurn } from '../contract.generated'
import type { ChatState } from './state'

const claude: ChatAgent = { agent: 'claude', ready: true }
const codex: ChatAgent = { agent: 'codex', ready: true }
const ready: ChatState = { agents: [claude, codex], agent: 'claude', askFirst: false, turns: [] }

const efforts: ChatEffort[] = ['low', 'medium', 'high', 'xhigh', 'max']
const model = (id: string, name: string, rest: Partial<ChatModel> = {}): ChatModel => ({ id, name, efforts, isDefault: false, isOld: false, ...rest })
/** Made up as the programs answer. The app always asks them, so no name is in the code. */
const claudeWithModels: ChatAgent = { ...claude, models: [
  model('opus', 'Opus 5.6', { isDefault: true }), model('sonnet', 'Sonnet 5.6', { efforts: ['low', 'medium', 'high'] }), model('haiku', 'Haiku 5.5', { efforts: [] }),
  model('opus-old', 'Opus 5.5', { isOld: true }), model('haiku-old', 'Haiku 4.5', { efforts: [], isOld: true }),
] }
const codexWithModels: ChatAgent = { ...codex, models: [
  model('sol', 'GPT-6.1 Sol', { isDefault: true, efforts: ['low', 'medium', 'high'] }), model('sol-old', 'GPT-5.5', { isOld: true, efforts: ['low'] }),
] }

const request: ChatPiece[] = [
  { kind: 'text', text: 'Alongue a troca ' },
  { kind: 'transition', fromId: 'mare', toId: 'brisa', name: 'Maré → Brisa' },
  { kind: 'text', text: ' e coloque ' },
  { kind: 'song', id: 'pulso', name: 'Pulso' },
  { kind: 'text', text: ' em segundo.' },
]
const changes = [
  { what: 'Troca Maré → Brisa', before: '16 segundos', after: '24 segundos' },
  { what: 'Pulso', before: '3º lugar', after: '2º lugar' },
]
const turn = (state: ChatTurn['state'], rest: Partial<ChatTurn> = {}): ChatTurn =>
  ({ id: 'turn', request, state, answer: '', changes: [], ...rest })
const talk = (last: ChatTurn, rest: Partial<ChatState> = {}): ChatState => ({ ...ready, turns: [last], ...rest })

const busy = 'Espere a IA terminar ou pare o pedido.'
const waiting = 'Aceite ou recuse a proposta antes de pedir outra coisa.'
/** Three hours and a half after noon in São Paulo, on the day of the tests. */
const later = '2026-12-24T18:30:00Z'

const working = talk(turn('working', { activity: 'Conferindo a fila', answer: 'Vou olhar a fila primeiro.' }), { blocked: busy })
const done = turn('done', {
  changes, heard: 'Você vai ouvir na próxima troca.', answer: 'Alonguei a troca e subi Pulso.',
})

export const chatScenes = {
  choosing: {
    title: 'Chat · escolher o agente',
    chat: {
      ...ready, agent: undefined, blocked: 'Escolha um agente para conversar.',
      agents: [{ ...claude, ready: false }, codex],
    },
  },
  install: {
    title: 'Chat · nenhuma IA instalada',
    chat: {
      ...ready, system: 'windows', agent: undefined, blocked: 'Escolha um agente para conversar.',
      agents: [
        { agent: 'claude', ready: false, problem: {
          code: 'agent_not_installed', text: 'O Claude Code não está instalado neste computador.', actions: ['checkAgents'],
          hint: 'Instale e verifique de novo.' } },
        { agent: 'codex', ready: false, problem: {
          code: 'agent_not_released', text: 'O Codex ainda não pode ser usado no deejAi.', actions: ['checkAgents'] } },
      ],
    },
  },
  missing: {
    title: 'Chat · nenhum agente pronto',
    chat: {
      ...ready, agent: 'codex', blocked: 'Conecte o Codex para conversar.',
      agents: [
        { agent: 'claude', ready: false, problem: {
          code: 'agent_not_installed', text: 'O Claude Code não está instalado.', actions: ['checkAgents'],
          hint: 'Instale pelo site claude.com/claude-code e verifique de novo.' } },
        { agent: 'codex', ready: false, problem: {
          code: 'not_logged_in', text: 'Você não está conectado à sua conta do Codex.', actions: ['checkAgents'],
          hint: 'Abra o Terminal do computador, digite "codex login", aperte Enter e siga a página que abrir no navegador.' } },
      ],
    },
  },
  first: { title: 'Chat · primeiro pedido', chat: ready },
  models: { title: 'Chat · modelo e esforço', chat: talk(done, { agents: [claudeWithModels, codexWithModels] }) },
  modelChosen: {
    title: 'Chat · modelo e esforço escolhidos',
    chat: talk(done, { agents: [{ ...claudeWithModels, model: { id: 'sonnet', name: 'Sonnet 5.6' }, effort: 'high' }, codexWithModels] }),
  },
  modelsMissing: { title: 'Chat · sem a lista de modelos', chat: talk(done) },
  modelsLocked: {
    title: 'Chat · outra IA que não está pronta',
    chat: talk(done, { agents: [claudeWithModels, { agent: 'codex', ready: false, problem: {
      text: 'O Codex não está conectado à sua conta.', hint: 'Entre na sua conta e verifique de novo.', actions: ['checkAgents'],
    } }] }),
  },
  modelGone: {
    title: 'Chat · modelo escolhido que sumiu',
    chat: talk(done, {
      blocked: 'O modelo Opus 4 não está mais disponível. Escolha outro para continuar.',
      agents: [{ ...claudeWithModels, model: { id: 'gone', name: 'Opus 4' }, modelProblem: {
        text: 'O modelo Opus 4 não está mais disponível no Claude Code.', hint: 'Escolha outro modelo ou volte ao padrão.', actions: ['chooseModel'],
      } }, codexWithModels],
    }),
  },
  modelRefused: {
    title: 'Chat · modelo que a conta recusa',
    chat: talk(turn('failed', { problem: {
      text: 'A sua conta do Claude não pode usar este modelo agora.',
      hint: 'Escolha outro modelo ou volte ao padrão e envie o pedido de novo.', actions: ['chooseModel', 'sendAgain'],
    } }), { agents: [{ ...claudeWithModels, model: { id: 'sonnet', name: 'Sonnet 5.6' } }, codexWithModels] }),
  },
  notOpened: {
    title: 'Chat · não abriu',
    chat: { ...ready, failed: 'O chat não abriu, mas a música continua. Quando puder, feche o deejAi e abra de novo.' },
  },
  working: { title: 'Chat · pensando', chat: working },
  retrying: {
    title: 'Chat · tentando de novo sozinho',
    chat: talk(turn('working', { retrying: {
      text: 'O Codex não conseguiu falar com o serviço pela internet. O Codex está tentando de novo sozinho.' } }),
    { agent: 'codex', blocked: busy }),
  },
  proposed: {
    title: 'Chat · esperando aprovação',
    chat: talk(turn('proposed', {
      proposalId: 'proposal', timeLeft: 80, changes, heard: 'Vale a partir da próxima troca.', answer: 'Dá para fazer as duas coisas.',
    }), { askFirst: true, blocked: waiting }),
  },
  late: {
    title: 'Chat · a troca já começou',
    chat: talk(turn('proposed', {
      proposalId: 'later', timeLeft: 20, question: 'A troca já começou. Quer alongar a próxima, de Lume para Brisa?',
      changes: [{ what: 'Troca Lume → Brisa', before: '8 segundos', after: '16 segundos' }],
    }), { blocked: waiting }),
  },
  lastSeconds: {
    title: 'Chat · últimos 10 segundos para responder',
    chat: talk(turn('proposed', {
      proposalId: 'proposal', timeLeft: 10, changes, heard: 'Vale a partir da próxima troca.', answer: 'Dá para fazer as duas coisas.',
    }), { askFirst: true, blocked: waiting }),
  },
  expired: {
    title: 'Chat · proposta expirada',
    chat: talk(turn('expired', { movedOn: true, answer: 'Dá para fazer as duas coisas.' }), { askFirst: true }),
  },
  expiredInPause: {
    title: 'Chat · proposta expirada, sem a música avançar',
    chat: talk(turn('expired', { movedOn: false }), { askFirst: true }),
  },
  done: { title: 'Chat · mudança feita', chat: talk(done) },
  doneLongAgo: {
    title: 'Chat · mudança que não dá mais para desfazer sozinha',
    chat: talk({ ...done, undoBlocked: 'Você mudou outra coisa depois. Use Desfazer no alto da tela.' }),
  },
  answered: {
    title: 'Chat · só uma resposta',
    chat: talk(turn('done', {
      request: [{ kind: 'text', text: 'Qual é a próxima?' }], answer: 'É Brisa, de Lia Vale.\nEla entra em um minuto e meio.',
    })),
  },
  formatted: {
    title: 'Chat · resposta com lista e tabela',
    chat: talk(turn('done', {
      request: [{ kind: 'text', text: 'O que você consegue fazer?' }],
      answer: `Posso cuidar da **Sala** com você:

- **Ver a fila:** o que toca agora e o que vem depois
- **Mudar a ordem:** por exemplo, subir *Pulso* para o segundo lugar
- **Ajustar as trocas:** de \`8\` a \`32\` segundos

### As próximas

| Música | Tom e andamento | Como entra |
| --- | --- | --- |
| Brisa | 9A, 122 BPM | Troca de graves em 16 segundos |
| Lume | 10A, 124 BPM | Corte no começo do refrão |
| Pulso | 10A, 125 BPM | Troca longa, de 32 segundos |

1. Diga o que quer mudar.
2. Confira a proposta.`,
    })),
  },
  undone: { title: 'Chat · pedido desfeito', chat: talk({ ...done, state: 'undone' }) },
  stopped: { title: 'Chat · pedido parado', chat: talk(turn('stopped')) },
  stoppedLate: {
    title: 'Chat · pedido parado, com algo que ficou',
    chat: talk(turn('stopped', { changes: [{ what: 'A próxima música já tinha entrado' }] })),
  },
  declined: { title: 'Chat · proposta recusada', chat: talk(turn('declined'), { askFirst: true }) },
  conflict: {
    title: 'Chat · você mexeu na mesma coisa',
    chat: talk(turn('conflict', { changes, problem: {
      text: 'Você mudou Pulso enquanto a IA trabalhava, então o pedido não entrou.',
      hint: 'A sua mudança continua valendo.', actions: ['sendAgain'],
    } })),
  },
  started: {
    title: 'Chat · parte do pedido já começou',
    chat: talk(turn('conflict', {
      started: [{ id: 'lume', name: 'Lume' }, { id: 'lume-2', name: 'Lume' }],
      changes: [{ what: 'Maré', before: '4ª posição', after: '2ª posição' }],
      problem: { text: 'Nada foi aplicado.', actions: ['applyRest', 'sendAgain'] },
    })),
  },
  allStarted: {
    title: 'Chat · tudo o que o pedido mudaria já começou',
    chat: talk(turn('conflict', {
      started: [{ id: 'lume', name: 'Lume' }], problem: { text: 'Nada foi aplicado.', actions: ['sendAgain'] },
    })),
  },
  warning: {
    title: 'Chat · limite do plano perto do fim',
    chat: talk(done, { warning: { text: 'O limite de uso do seu plano do Claude está perto do fim.', resetsAt: later } }),
  },
  limit: {
    title: 'Chat · limite do plano esgotado',
    chat: talk(turn('failed', { problem: {
      text: 'O limite de uso do seu plano do Claude acabou por enquanto.', resetsAt: later,
      hint: 'Ele volta sozinho.', actions: ['switchAgent'],
    } })),
  },
  limitWithoutTime: {
    title: 'Chat · limite esgotado, sem saber a hora',
    chat: talk(turn('failed', { problem: {
      text: 'O limite de uso do seu plano do Codex acabou por enquanto.', hint: 'Ele volta sozinho.', actions: ['switchAgent'],
    } }), { agent: 'codex' }),
  },
  offline: {
    title: 'Chat · sem internet',
    chat: talk(turn('failed', { problem: {
      text: 'O Claude Code não conseguiu falar com o serviço pela internet.',
      hint: 'Confira sua conexão e envie o pedido de novo.', actions: ['sendAgain'],
    } })),
  },
  tooLong: {
    title: 'Chat · conversa longa demais',
    chat: talk(turn('failed', { problem: {
      text: 'Esta conversa ficou longa demais para o Claude.',
      hint: 'Comece uma conversa nova. O seu projeto continua como está.', actions: ['newConversation'],
    } }), { blocked: 'Comece uma conversa nova para continuar.' }),
  },
  replaced: {
    title: 'Chat · projeto trocado no meio do pedido',
    chat: talk(turn('failed', { problem: {
      text: 'Você abriu outro projeto antes de o pedido terminar, então nada mudou.', actions: [],
    } })),
  },
  refused: {
    title: 'Chat · ação recusada',
    chat: { ...working, refusal: 'Este pedido já terminou.' },
  },
  long: {
    title: 'Chat · conversa e nomes longos',
    chat: {
      ...ready,
      turns: Array.from({ length: 30 }, (_, i): ChatTurn => ({
        ...done, id: 'turn-' + i, answer: Array(12).fill('Uma resposta comprida, com um link https://exemplo.invalid/' + 'a'.repeat(80)).join(' '),
        request: [{ kind: 'song', id: 'pulso', name: 'Pulso'.repeat(30) }],
        changes: Array.from({ length: 12 }, (_, j) => ({ what: 'Música '.repeat(10) + j, before: `${j + 9}º lugar`, after: `${j + 1}º lugar` })),
      })),
    },
  },
} satisfies Record<string, { title: string, chat: ChatState }>
