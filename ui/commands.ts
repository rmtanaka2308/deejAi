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

function parseEvent(text: string): ChangeEvent {
  const event = JSON.parse(text)
  if (!event || typeof event.projectId !== 'string' || !event.projectId ||
      !Number.isSafeInteger(event.revision) || event.revision < 0 ||
      typeof event.canUndo !== 'boolean' || typeof event.canRedo !== 'boolean' ||
      !Array.isArray(event.affectedIds) || !event.affectedIds.every((id: unknown) => typeof id === 'string'))
    throw new Error('O motor enviou uma alteração inválida.')
  return event
}

export function createClient(transport: Transport) {
  async function send(request: Request): Promise<Response> {
    return JSON.parse(await transport.send(JSON.stringify(request)))
  }
  const read = () => send({ op: 'readProject' })
  const beginTransaction = (label: string) => send({ op: 'beginTransaction', label })
  const commitTransaction = () => send({ op: 'commitTransaction' })

  async function withTransaction<T>(label: string, fn: () => T | Promise<T>): Promise<T> {
    const opened = await beginTransaction(label)
    if (!opened.ok) throw opened.error
    let result: T
    try {
      result = await fn()
    } catch (error) {
      // Cleanup failure must not replace the original editing error.
      await commitTransaction().catch(() => {})
      throw error
    }
    const closed = await commitTransaction()
    if (!closed.ok) throw closed.error
    return result
  }

  function subscribe(notify: (update: Update) => void, onError: (error: unknown) => void) {
    let active = true
    let baseline: Pick<ChangeEvent, 'projectId' | 'revision'> | undefined
    let target: ChangeEvent | undefined
    let reading = false
    let invalidated = false

    function report(error: unknown) {
      if (!active) return
      try { onError(error) } catch { /* Isolate listeners on the JUCE dispatcher. */ }
    }

    function deliver(update: Update) {
      baseline = { projectId: update.projectId, revision: update.revision }
      try { notify(update) } catch (error) { report(error) }
    }

    async function refresh() {
      if (reading || !active) return
      reading = true
      let requested = target
      try {
        // One outstanding read. Retry once for an unchanged target, even if
        // the motor keeps returning a stale snapshot.
        let retried = false
        while (active) {
          requested = target
          invalidated = false
          const result = await read()
          if (!active) return
          if (!result.ok) throw result.error
          if (!result.project?.id) throw new Error('O motor não enviou o projeto.')
          const projectId = result.project.id
          const unchanged = requested === target && !invalidated
          // A read started after the event names the open project, so a different
          // project means the event is the outdated one.
          const behind = target &&
            (target.projectId === projectId ? target.revision > result.revision : !unchanged)
          if (invalidated || behind) {
            if (retried && unchanged)
              throw new Error('O motor ainda não enviou a versão atual do projeto.')
            retried = unchanged
            continue
          }
          target = undefined
          reading = false
          if (projectId !== baseline?.projectId || result.revision > baseline.revision)
            deliver({ ...result, projectId, affectedIds: [] })
          return
        }
      } catch (error) {
        const changedDuringRead = target !== requested || invalidated
        if (!changedDuringRead) target = undefined
        reading = false
        report(error)
        if (changedDuringRead && active) void refresh()
      }
    }

    function invalidate() {
      invalidated = true
      void refresh()
    }

    const stop = transport.listen(text => {
      if (!active) return
      let change: ChangeEvent
      try { change = parseEvent(text) } catch (error) {
        report(error)
        invalidate()
        return
      }
      const latest = target ?? baseline
      if (change.projectId === latest?.projectId && change.revision <= latest.revision) return
      if (!reading && change.projectId === baseline?.projectId && change.revision === baseline.revision + 1) {
        deliver(change)
        return
      }
      target = change
      void refresh()
    })
    const doc = globalThis.document
    function visibilityChanged() {
      if (doc.visibilityState === 'visible') invalidate()
    }
    doc?.addEventListener('visibilitychange', visibilityChanged)
    void refresh()
    return () => {
      active = false
      doc?.removeEventListener('visibilitychange', visibilityChanged)
      stop()
    }
  }

  return {
    execute: (command: Command) => send({ op: 'execute', command }),
    group: (label: string, commands: Command[]) => send({ op: 'executeGroup', label, commands }),
    beginTransaction, commitTransaction, withTransaction,
    undo: () => send({ op: 'undo' }),
    redo: () => send({ op: 'redo' }),
    read, subscribe,
  }
}
