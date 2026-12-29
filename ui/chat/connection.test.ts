// Acceptance tests for the piece between the engine and the chat, with a false engine.
import { afterEach, beforeEach, expect, it, vi } from 'vitest'
import type { Transport } from '../commands'
import type { ChatStatus, ChatText, ChatTurn, Request, Response } from '../contract.generated'
import { createChat } from './connection'

const ok = { ok: true, revision: 0, canUndo: false, canRedo: false } as const
const refused = (code: 'Unavailable' | 'NotFound', message: string): Response =>
  ({ ...ok, ok: false, error: { code, path: 'action', message } })

let page: EventTarget & { visibilityState: string }
beforeEach(() => {
  page = Object.assign(new EventTarget(), { visibilityState: 'visible' })
  vi.stubGlobal('document', page)
})
afterEach(() => vi.unstubAllGlobals())
/** Lets every answer that is ready arrive. */
const settle = () => new Promise(done => setTimeout(done))

const turn = (id: string, answer = '', state: ChatTurn['state'] = 'working'): ChatTurn =>
  ({ id, request: [{ kind: 'text', text: 'Oi' }], state, answer, changes: [] })
const status = (revision: number, ...turns: ChatTurn[]): ChatStatus =>
  ({ revision, agents: [{ agent: 'claude', ready: true }], agent: 'claude', askFirst: false, turns })

function openEngine(chat?: ChatStatus) {
  const listeners = new Set<{ event: string, receive(text: string): void }>()
  const send = (event: string, value: unknown) =>
    listeners.forEach(listener => listener.event === event && listener.receive(JSON.stringify(value)))
  const engine = {
    chat, asked: [] as Request[],
    /** Takes the place of the usual answer. */
    answer: (_request: Request): Response | Promise<Response> | undefined => undefined,
    get reads() { return engine.asked.filter(({ op }) => op === 'readChat').length },
    /** The AI writes a little more. A piece that is `lost` never reaches the page. */
    write(text: string, lost = false) {
      const { revision, turns } = engine.chat!
      const last = turns.at(-1)!
      engine.chat = { ...engine.chat!, revision: revision + 1, turns: [...turns.slice(0, -1), { ...last, answer: last.answer + text }] }
      if (!lost) send('chatText', { revision: revision + 1, turnId: last.id, text } satisfies ChatText)
    },
    emit(next: ChatStatus) {
      engine.chat = next
      send('chatChanged', next)
    },
    send,
  }
  const transport: Transport = {
    async send(text) {
      const request: Request = JSON.parse(text)
      engine.asked.push(request)
      const answer = await engine.answer(request) ??
        (engine.chat ? { ...ok, chat: engine.chat } : refused('Unavailable', 'O chat com a IA não está disponível agora.'))
      return JSON.stringify(answer)
    },
    listen(event: string, receive: (text: string) => void) {
      const listener = { event, receive }
      listeners.add(listener)
      return () => { listeners.delete(listener) }
    },
  }
  const chatPage = createChat(transport)
  const drawn = vi.fn()
  const close = chatPage.subscribe(drawn)
  return { engine, drawn, close, act: chatPage.act, state: chatPage.state, listeners }
}
const last = (state?: { turns: ChatTurn[] }) => state?.turns.at(-1)

it('reads why automatic mode stopped even if the refusal comes without a change event', async () => {
  const { engine, state, act } = openEngine(status(1))
  await settle()
  const problem = { text: 'Conecte uma IA.', actions: [] }
  engine.chat = { ...status(2), autoMode: { on: false, problem } }
  engine.answer = request => request.op === 'chat' ? refused('Unavailable', problem.text) : undefined
  expect(await act({ kind: 'setAutoMode', on: true })).toBe(false)
  await settle()
  expect(state()?.autoMode?.problem).toEqual(problem)
})

it('shows what the engine sent', async () => {
  // The same text the engine sends in contract/ChatContractTests.cpp.
  const sent = JSON.parse('{"agent":"claude","agents":[{"agent":"claude","ready":true},{"agent":"codex","problem":{"actions":["checkAgents"],"hint":"Instale o Codex e verifique de novo.","text":"O Codex não está instalado."},"ready":false}],"askFirst":true,"blocked":"Responda à proposta antes de pedir outra coisa.",' +
    '"turns":[{"answer":"Feito.","changes":[{"after":"2º lugar","before":"3º lugar","what":"Pulso"}],"heard":"Você vai ouvir na próxima troca.","id":"t1","request":[{"kind":"text","text":"Sobe "},{"id":"s4","kind":"song","name":"Pulso"}],"state":"done","undoBlocked":"Você mudou outra coisa depois."},' +
    '{"answer":"","changes":[{"what":"Passa para a próxima música"}],"id":"t2","proposalId":"p1","question":"A troca já começou. Vale para a próxima?","request":[{"kind":"text","text":"Alonga "},{"fromId":"s1","kind":"transition","name":"Maré → Lume","toId":"s2"}],"state":"proposed"}],' +
    '"warning":{"resetsAt":"2026-12-24T21:30:00Z","text":"O limite de uso do seu plano do Claude está perto do fim."}}')
  const { state } = openEngine({ revision: 1, ...sent })
  await settle()
  expect(state()).toEqual(sent)
})

it('adds each piece of text without asking for the conversation again', async () => {
  const { engine, state, drawn } = openEngine(status(1, turn('old', 'Pronto.', 'done'), turn('new')))
  await settle()
  const before = state()!
  drawn.mockClear()
  for (const piece of ['Maré ', 'já ', 'está ', 'na fila.']) engine.write(piece)
  expect(last(state())?.answer).toBe('Maré já está na fila.')
  expect(drawn).toHaveBeenCalledTimes(4)
  expect(engine.reads).toBe(1)
  // The rest is the same object, so a long conversation is not drawn again on each piece.
  expect(state()!.turns[0]).toBe(before.turns[0])
})

it('gets the whole text back after losing a piece, being hidden or opening again', async () => {
  const { engine, state, close, listeners } = openEngine(status(1, turn('t')))
  await settle()
  engine.write('Vou ', true)
  engine.write('trocar ')
  await settle()
  expect(last(state())?.answer).toBe('Vou trocar ')
  expect(engine.reads).toBe(2)

  // Pieces go on arriving while the page reads, one of them lost, and no other comes after them.
  let arrive!: (answer: Response) => void
  const slow = new Promise<Response>(done => { arrive = done })
  engine.answer = request => request.op === 'readChat' ? slow : undefined
  engine.write('a ', true)
  engine.write('terceira ')
  const early = engine.chat!
  engine.write('por ', true)
  engine.write('Pulso.')
  engine.answer = () => undefined
  arrive({ ...ok, chat: early })
  await settle()
  expect(last(state())?.answer).toBe('Vou trocar a terceira por Pulso.')

  page.visibilityState = 'hidden'
  page.dispatchEvent(new Event('visibilitychange'))
  engine.write(' Pronto.', true)
  page.visibilityState = 'visible'
  page.dispatchEvent(new Event('visibilitychange'))
  await settle()
  expect(last(state())?.answer).toBe('Vou trocar a terceira por Pulso. Pronto.')
  close()
  expect(listeners.size).toBe(0)
})

it('never goes back to an older state, whichever way it comes', async () => {
  const { engine, state } = openEngine(status(5, turn('t', 'Certo.', 'done')))
  await settle()
  engine.send('chatChanged', status(4, turn('t', 'Cer')))
  engine.send('chatText', { revision: 5, turnId: 't', text: 'o.' })
  await settle()
  expect(last(state())).toMatchObject({ state: 'done', answer: 'Certo.' })
  engine.emit(status(6))
  expect(state()?.turns).toEqual([])
})

it('asks the engine, brings the new state and keeps the reason of a refusal until the next action', async () => {
  const { engine, state, act } = openEngine(status(1))
  await settle()
  const send = { kind: 'send', request: [{ kind: 'text', text: 'Troca ' }, { kind: 'song', id: 's3', name: 'Pulso' }] } as const
  engine.answer = request => request.op === 'chat' ? { ...ok, chat: status(2, turn('t')) } : undefined
  expect(await act({ ...send, request: [...send.request] })).toBe(true)
  expect(engine.asked.at(-1)).toEqual({ op: 'chat', action: send })
  expect(last(state())?.id).toBe('t')

  engine.answer = () => refused('NotFound', 'Esta proposta já mudou. Confira a nova.')
  expect(await act({ kind: 'accept', proposalId: 'old' })).toBe(false)
  expect(state()?.refusal).toBe('Esta proposta já mudou. Confira a nova.')
  expect(last(state())?.id).toBe('t')
  // An engine that does not answer is told too, in words for the person.
  engine.answer = () => Promise.reject(new Error('Closed'))
  expect(await act({ kind: 'stop', turnId: 't' })).toBe(false)
  expect(state()?.refusal).toBe('Algo deu errado no deejAi. Tente de novo.')

  engine.answer = () => undefined
  engine.chat = status(3)
  expect(await act({ kind: 'newConversation' })).toBe(true)
  expect(state()).not.toHaveProperty('refusal')
})

it('keeps the place and the size of the chat without touching what the person reads', async () => {
  const { engine, state, act } = openEngine(status(1))
  await settle()
  engine.answer = () => refused('NotFound', 'Esta proposta já mudou. Confira a nova.')
  await act({ kind: 'accept', proposalId: 'p' })
  const before = state()
  const layout = { place: 'side', width: 420 } as const
  const asked: Request[] = []
  engine.answer = request => { asked.push(request); return undefined }
  expect(await act({ kind: 'setLayout', layout })).toBe(true)
  expect(asked).toEqual([{ op: 'chat', action: { kind: 'setLayout', layout } }])
  // The reason of the last refusal is still there, and failing to keep a size is not worth a warning.
  expect(state()).toBe(before)
  engine.answer = () => refused('Unavailable', 'O chat com a IA não está disponível agora.')
  await act({ kind: 'setLayout', layout })
  expect(state()).toBe(before)
})

it('says nothing while the app has no chat, and shows it as soon as there is one', async () => {
  const { engine, state, drawn } = openEngine()
  await settle()
  expect(state()).toBeUndefined()
  expect(drawn).not.toHaveBeenCalled()
  engine.emit(status(1))
  expect(state()?.agent).toBe('claude')
})
