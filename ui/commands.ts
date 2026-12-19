import type { ChangeEvent, Command, ErrorCode, ProjectSnapshot, Request, Response } from './contract.generated'

export type Transport = {
  send(text: string): Promise<string>
  listen(receive: (text: string) => void): () => void
}

export function newId() {
  // WebKit's custom scheme may lack randomUUID, which requires a secure context.
  const bytes = crypto.getRandomValues(new Uint8Array(16))
  bytes[6] = (bytes[6] & 0x0f) | 0x40
  bytes[8] = (bytes[8] & 0x3f) | 0x80
  const hex = Array.from(bytes, byte => byte.toString(16).padStart(2, '0')).join('')
  return [hex.slice(0, 8), hex.slice(8, 12), hex.slice(12, 16), hex.slice(16, 20), hex.slice(20)].join('-')
}

const messages = {
  InvalidId: 'O identificador deste item é inválido.',
  DuplicateId: 'Já existe um item com esse identificador.',
  NotFound: 'Este item não foi encontrado.',
  InvalidValue: 'Confira o valor informado.',
  OutOfRange: 'A ação está fora dos limites permitidos.',
  Overflow: 'O valor é grande demais.',
  InvalidTarget: 'Escolha outro destino.',
  CircularRoute: 'O som voltaria ao ponto de partida. Escolha outra saída.',
  EmptyGroup: 'Escolha pelo menos uma alteração.',
  GroupAlreadyActive: 'Termine a edição atual primeiro.',
  NoActiveGroup: 'Não há edição em andamento.',
  ReentrancyNotAllowed: 'Aguarde o fim da alteração atual.',
  InvalidJson: 'Não foi possível ler o pedido.',
  InvalidUtf8: 'O texto contém caracteres inválidos.',
  TooLarge: 'O pedido é grande demais. Divida em partes.',
  TooDeep: 'O pedido tem níveis demais.',
  MissingField: 'Falta uma informação necessária.',
  UnknownField: 'Uma informação não foi reconhecida.',
  WrongType: 'Confira o formato do valor informado.',
  UnknownOperation: 'Esta ação não está disponível.',
  UnknownCommand: 'Esta edição não está disponível.',
} satisfies Record<ErrorCode, string>

export function errorMessage(code: ErrorCode) {
  return messages[code]
}

type Update = ChangeEvent & { project?: ProjectSnapshot }

export function createClient(transport: Transport) {
  async function send(request: Request): Promise<Response> {
    return JSON.parse(await transport.send(JSON.stringify(request)))
  }
  let snapshotRevision = 0
  async function read() {
    const result = await send({ op: 'readProject' })
    if (result.ok && result.project) snapshotRevision = Math.max(snapshotRevision, result.revision)
    return result
  }

  function subscribe(notify: (update: Update) => void, onError: (error: unknown) => void) {
    let revision = 0
    let active = true
    let pending = 0

    async function refresh() {
      const result = await send({ op: 'readProject' })
      if (!active || result.revision <= Math.max(revision, snapshotRevision) || result.revision < pending) return
      if (!result.ok) throw result.error
      if (!result.project) throw new Error('O motor não enviou o projeto.')
      revision = result.revision
      notify({ ...result, affectedIds: [] })
    }

    const stop = transport.listen(text => {
      const event: ChangeEvent = JSON.parse(text)
      revision = Math.max(revision, snapshotRevision)
      if (!active || event.revision <= Math.max(revision, pending)) return
      if (event.revision !== revision + 1) {
        pending = event.revision
        void refresh().catch(error => { if (active) onError(error) })
        return
      }
      revision = event.revision
      notify(event)
    })
    return () => { active = false; stop() }
  }
  return {
    execute: (command: Command) => send({ op: 'execute', command }),
    group: (label: string, commands: Command[]) => send({ op: 'executeGroup', label, commands }),
    beginTransaction: (label: string) => send({ op: 'beginTransaction', label }),
    commitTransaction: () => send({ op: 'commitTransaction' }),
    undo: () => send({ op: 'undo' }),
    redo: () => send({ op: 'redo' }),
    read, subscribe,
  }
}
