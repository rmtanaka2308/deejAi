import { createClient, errorMessage, type Transport } from '../commands'
import type { ChatOperation, ChatStatus, ChatText, Response } from '../contract.generated'
import type { ChatAct, ChatState } from './state'

function parse(text: string): ChatStatus {
  const status = JSON.parse(text)
  if (!status || !Number.isSafeInteger(status.revision) || !Array.isArray(status.agents) || !Array.isArray(status.turns))
    throw new Error('O motor enviou um estado inválido do chat.')
  return status
}

/**
 * Joins the chat to the engine, like createRoom for the Sala. `subscribe` and `state` are the two halves of
 * useSyncExternalStore, and `act` is always the same function. The state is missing while the app has no chat.
 */
export function createChat(transport: Transport) {
  const client = createClient(transport)
  let status: ChatStatus | undefined
  let state: ChatState | undefined
  let refusal: string | undefined
  let notify = () => {}
  let active = false, reading = false, readAgain = false

  function draw() {
    if (!active || !status) return
    const { revision: _, ...shown } = status
    state = refusal === undefined ? shown : { ...shown, refusal }
    notify()
  }

  function receive(next?: ChatStatus) {
    // The answer to an action and the event may come in any order.
    if (!next || status && next.revision <= status.revision) return
    status = next
    draw()
  }

  function add({ revision, turnId, text }: ChatText) {
    if (status && revision <= status.revision) return
    // It only fits the state right before it. With any other, a piece is missing.
    if (!status || revision !== status.revision + 1) return void read()
    status = { ...status, revision, turns: status.turns.map(turn =>
      turn.id === turnId ? { ...turn, answer: turn.answer + text } : turn) }
    draw()
  }

  async function read() {
    // What the page misses during a reading may come after the answer to it.
    readAgain = reading
    if (reading) return
    reading = true
    do {
      readAgain = false
      try {
        const response = await client.ask({ op: 'readChat' })
        // Without a chat there is nothing to tell the person, because the rest of the app works.
        if (response.ok) receive(response.chat)
      } catch { /* The next event asks again. */ }
    } while (readAgain && active)
    reading = false
  }

  const act: ChatAct = async (action: ChatOperation) => {
    // The page already shows it, so there is nothing to draw or to tell. At worst, the next run starts with another size.
    if (action.kind === 'setLayout') return client.ask({ op: 'chat', action }).then(({ ok }) => ok, () => false)
    let response: Response | undefined
    try { response = await client.ask({ op: 'chat', action }) } catch { /* Told below. */ }
    // Only what the chat itself refuses comes with words for the person. A text that is too long, for one, does not.
    if (response?.ok) refusal = undefined
    else if (response?.error.path === 'action') refusal = response.error.message
    else refusal = errorMessage(response?.error.code ?? 'InternalError')
    if (response?.ok) receive(response.chat)
    // A refused start can still set the problem and its recovery actions in the engine.
    else if (action.kind === 'setAutoMode') await read()
    draw()
    return !!response?.ok
  }

  function subscribe(listener: () => void) {
    active = true
    notify = listener
    const hear = (event: 'chatChanged' | 'chatText', take: (text: string) => void) => transport.listen(event, text => {
      try { take(text) } catch { void read() }
    })
    const stops = [
      hear('chatChanged', text => receive(parse(text))),
      hear('chatText', text => add(JSON.parse(text))),
    ]
    const shown = () => { if (document.visibilityState === 'visible') void read() }
    document.addEventListener('visibilitychange', shown)
    void read()
    return () => {
      active = false
      document.removeEventListener('visibilitychange', shown)
      stops.forEach(stop => stop())
    }
  }

  return { subscribe, state: () => state, act }
}
