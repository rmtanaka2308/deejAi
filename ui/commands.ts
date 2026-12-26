import type {
  ChangeEvent, Command, ErrorCode, Job, JobRequest, JobState, ProjectSnapshot, Request, Response, SampleRange,
} from './contract.generated'
import { applyChanges } from './projectChanges'

export type Transport = {
  send(text: string): Promise<string>
  listen(
    event: 'projectChanged' | 'jobChanged' | 'roomChanged' | 'roomReading' | 'chatChanged' | 'chatText',
    receive: (text: string) => void,
  ): () => void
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
  SessionChanged: 'O projeto foi trocado antes do fim. Tente de novo.',
  MediaUnreadable: 'Não foi possível ler o áudio. Confira se o arquivo está acessível e se toca até o fim.',
  MediaWriteFailed: 'Não foi possível guardar o áudio. Confira o espaço livre e a permissão da pasta.',
  JobUnavailable: 'Esta ação não está disponível agora.',
  AudioUnavailable: 'Nenhuma saída de som foi encontrada. Conecte fones ou caixas de som e tente de novo.',
  AudioEngineUnavailable: 'O motor de som não abriu. Reinicie o deejAi e tente de novo.',
  AnalysisUnavailable: 'A análise de músicas não está funcionando. Instale o deejAi de novo.',
  HistoryRefused: 'Não dá para desfazer ou refazer isso agora.',
  SaveFailed: 'Não deu para salvar. Tente de novo em outra pasta.',
  OpenFailed: 'Não deu para abrir este projeto. Tente de novo.',
  Unavailable: 'Esta ação não está disponível agora.',
  InternalError: 'Algo deu errado no deejAi. Tente de novo.',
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

// Who subscribes always gets the whole project, and never has to know whether it was read or assembled.
type Update = Omit<ChangeEvent, 'changes'> & { project: ProjectSnapshot }

const invalidChange = 'O motor enviou uma alteração inválida.'

function parseEvent(text: string): ChangeEvent {
  const event = JSON.parse(text)
  if (!event || typeof event.projectId !== 'string' || !event.projectId ||
      !Number.isSafeInteger(event.revision) || event.revision < 0 ||
      typeof event.canUndo !== 'boolean' || typeof event.canRedo !== 'boolean' ||
      !Array.isArray(event.affectedIds) || !event.affectedIds.every((id: unknown) => typeof id === 'string'))
    throw new Error(invalidChange)
  return event
}

const jobStates = {
  queued: false, running: false, done: true, failed: true, cancelled: true,
} satisfies Record<JobState, boolean>

export function isFinished(job: Job) {
  return jobStates[job.state]
}

function parseJob(text: string): Job {
  const job = JSON.parse(text)
  if (!job || typeof job.id !== 'string' || !job.id ||
      !Number.isSafeInteger(job.revision) || job.revision < 0 ||
      typeof job.kind !== 'string' || !job.kind || !Object.hasOwn(jobStates, job.state) ||
      typeof job.cancellable !== 'boolean' || !['undefined', 'number'].includes(typeof job.progress))
    throw new Error('O motor enviou um andamento inválido.')
  return job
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
    let baseline: Update | undefined
    let target: ChangeEvent | undefined
    let reading = false
    let invalidated = false

    function report(error: unknown) {
      if (!active) return
      try { onError(error) } catch { /* Isolate listeners on the JUCE dispatcher. */ }
    }

    function deliver(update: Update) {
      baseline = update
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
            deliver({ ...result, project: result.project, projectId, affectedIds: [] })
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

    const stop = transport.listen('projectChanged', text => {
      if (!active) return
      let change: ChangeEvent
      try { change = parseEvent(text) } catch (error) {
        report(error)
        invalidate()
        return
      }
      const latest = target ?? baseline
      if (change.projectId === latest?.projectId && change.revision <= latest.revision) return
      const { changes, ...rest } = change
      if (changes !== undefined && !reading && change.projectId === baseline?.projectId &&
          change.revision === baseline.revision + 1) {
        let project: ProjectSnapshot
        try { project = applyChanges(baseline.project, changes) } catch (cause) {
          report(new Error(invalidChange, { cause }))
          target = change
          void refresh()
          return
        }
        deliver({ ...rest, project })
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

  // Delivers every active job and the ones finished a short time ago, in the order they started.
  function subscribeJobs(notify: (jobs: Job[]) => void, onError: (error: unknown) => void) {
    let active = true
    let jobs: Job[] = []
    let loaded = false
    let reading = false
    let readAgain = false
    let undelivered = false

    function report(error: unknown) {
      if (!active) return
      try { onError(error) } catch { /* Isolate listeners on the JUCE dispatcher. */ }
    }

    function deliver() {
      try { notify([...jobs]) } catch (error) { report(error) }
    }

    function merge(job: Job) {
      const index = jobs.findIndex(({ id }) => id === job.id)
      if (index >= 0 && jobs[index].revision >= job.revision) return false
      if (index >= 0) jobs[index] = job
      else jobs.push(job)
      return true
    }

    async function refresh() {
      if (reading) {
        readAgain = true
        return
      }
      reading = true
      do {
        readAgain = false
        undelivered = false
        try {
          const result = await send({ op: 'listJobs' })
          if (!active) return
          if (!result.ok) throw result.error
          const { jobs: listed, jobsRevision } = result
          if (!listed || jobsRevision === undefined) throw new Error('O motor não enviou os trabalhos.')
          // Keep what changed after the list was made. Anything older and missing was forgotten.
          const newer = jobs.filter(job => job.revision > jobsRevision)
          jobs = [...listed]
          newer.forEach(merge)
          loaded = true
          deliver()
        } catch (error) {
          report(error)
          // No other event may come, so what arrived during this reading asks for a new one.
          if (undelivered) readAgain = true
        }
      } while (readAgain && active)
      reading = false
    }

    const stop = transport.listen('jobChanged', text => {
      if (!active) return
      let job: Job
      try { job = parseJob(text) } catch (error) {
        report(error)
        void refresh()
        return
      }
      if (!merge(job)) return
      if (loaded) deliver()
      else if (reading) undelivered = true
      else void refresh()
    })
    const doc = globalThis.document
    function visibilityChanged() {
      if (doc.visibilityState === 'visible') void refresh()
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
    chooseMediaFile: () => send({ op: 'chooseMediaFile' }),
    play: () => send({ op: 'play' }),
    pause: () => send({ op: 'pause' }),
    stop: () => send({ op: 'stop' }),
    readTransport: () => send({ op: 'readTransport' }),
    seek: (sample: number) => send({ op: 'seek', sample }),
    startJob: (job: JobRequest) => send({ op: 'startJob', job }),
    cancelJob: (jobId: string) => send({ op: 'cancelJob', jobId }),
    listJobs: () => send({ op: 'listJobs' }),
    // Beats, blocks and energy only come for a range.
    readAnalysis: (mediaId: string, range?: SampleRange) =>
      send({ op: 'readAnalysis', mediaId, ...(range && { range }) }),
    // To draw them, use createSpectrum(), which asks for little and only once.
    readSpectrum: (mediaId: string, range: SampleRange) => send({ op: 'readSpectrum', mediaId, range }),
    subscribeJobs,
    execute: (command: Command) => send({ op: 'execute', command }),
    group: (label: string, commands: Command[]) => send({ op: 'executeGroup', label, commands }),
    beginTransaction, commitTransaction, withTransaction,
    undo: () => send({ op: 'undo' }),
    redo: () => send({ op: 'redo' }),
    readRoom: () => send({ op: 'readRoom' }),
    ask: send,
    read, subscribe,
  }
}
