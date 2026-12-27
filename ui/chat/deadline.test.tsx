// Acceptance tests for the time to answer a proposal, the expired one and the request that can enter only in part (#77).
// Here is what is written and what a reader hears. Clicks, focus and colors need a page: selfTest/testChat.tsx.
import { act, StrictMode } from 'react'
import { createRoot } from 'react-dom/client'
import { renderToStaticMarkup } from 'react-dom/server'
import { expect, it, vi } from 'vitest'
import { ChatDock } from '../components/ChatDock'
import type { ChatTurn } from '../contract.generated'
import { scenes } from '../room/scenes'
import { chatScenes } from './scenes'
import type { ChatState } from './state'
import { chatAnnouncement, pending, timeSpoken, timeText } from './texts'

const { proposed, lastSeconds, expired, expiredInPause, started, allStarted, conflict } = chatScenes
/** The same chat with something else in its last request. */
const change = (chat: ChatState, rest: Partial<ChatTurn>): ChatState => ({ ...chat, turns: [{ ...chat.turns[0], ...rest }] })
const left = (timeLeft: number, proposalId = 'proposal') => change(proposed.chat, { timeLeft, proposalId })

const text = (html: string) => html.replace(/<[^>]+>/g, ' ').replace(/\s+/g, ' ').trim()
function show(chat: ChatState, opened = true) {
  const html = renderToStaticMarkup(<ChatDock chat={chat} act={async () => true} room={scenes.playing.state} opened={opened}>{null}</ChatDock>)
  // While the chat is closed, only the bar is on the screen.
  const seen = opened ? html : html.split(/<div[^>]*hidden=""/)[0]
  const byId = (id: string) => text(seen.split(` id="${id}"`)[1]?.replace(/^[^>]*>/, '').split(/<\/(?:p|h\d|span|div)>/)[0] ?? '')
  const attribute = (tag: string, name: string) => new RegExp(` ${name}="([^"]*)"`).exec(tag)?.[1]
  const name = (tag: string) => attribute(tag, 'aria-label') ?? byId(attribute(tag, 'aria-labelledby') ?? '')
  const talk = seen.split('aria-label="Conversa"')[1]?.split('<textarea')[0] ?? ''
  return {
    seen, text: text(seen),
    timers: [...seen.matchAll(/<[^>]*role="timer"[^>]*>/g)].map(([tag]) => ({ name: name(tag), live: attribute(tag, 'aria-live') })),
    /** Each list of the conversation, with its name and its lines. */
    lists: [...talk.matchAll(/(<ul[^>]*>)(.*?)<\/ul>/g)].map(([, tag, inside]) =>
      ({ name: name(tag), lines: inside.split('</li>').slice(0, -1).map(text) })),
    /** The buttons of the conversation in the order of Tab, with what explains each one. */
    buttons: [...talk.matchAll(/(<button[^>]*>)(.*?)<\/button>/g)].map(([, tag, inside]) => ({
      name: attribute(tag, 'aria-label') ?? text(inside),
      explained: (attribute(tag, 'aria-describedby') ?? '').split(' ').filter(Boolean).map(byId).join(' '),
    })),
  }
}
/** Everything a reader hears while the chat goes through these states. */
const heard = (...states: ChatState[]) =>
  states.slice(1).map((state, i) => chatAnnouncement(states[i], state)).filter(Boolean)

/** Static markup skips effects. Mount the dock with just enough of a page to record writes to its live region. */
function announcements(...states: ChatState[]) {
  const words: string[] = []
  const events = { addEventListener() {}, removeEventListener() {} }
  function element(tagName: string) {
    let status = false
    return {
      ...events, nodeType: 1, tagName, ownerDocument: page, style: {},
      appendChild() {}, removeChild() {}, removeAttribute() {},
      setAttribute(name: string, value: string) { if (name === 'role' && value === 'status') status = true },
      set textContent(value: string) { if (status && value) words.push(value) },
    }
  }
  const page = {
    ...events, nodeType: 9, activeElement: null, createElement: element, createTextNode: (nodeValue: string) => ({ nodeValue }),
    createElementNS: (_: string, tag: string) => element(tag),
  }
  vi.stubGlobal('IS_REACT_ACT_ENVIRONMENT', true)
  vi.stubGlobal('Element', class {})
  vi.stubGlobal('window', { HTMLIFrameElement: class {}, Element, ...events })
  vi.stubGlobal('document', page)
  vi.stubGlobal('ResizeObserver', class { observe() {} disconnect() {} })
  const root = createRoot(element('DIV') as unknown as Element)
  try {
    for (const chat of states) act(() => root.render(<StrictMode>
      <ChatDock chat={chat} act={async () => true} room={scenes.playing.state}>{null}</ChatDock>
    </StrictMode>))
    return words
  } finally {
    act(() => root.unmount())
    vi.unstubAllGlobals()
  }
}

it('announces a proposal already in its last seconds on mount only once', () => {
  expect(announcements(left(8), left(7))).toEqual([expect.stringContaining('Você tem 8 segundos para responder.')])
})

it('announces songs that already started on mount only once', () => {
  expect(announcements(started.chat, { ...started.chat })).toEqual([
    expect.stringContaining('Nada foi aplicado. Já começaram ou estão prestes a tocar: Lume, Lume.'),
  ])
})

it('does not announce an idle chat or old answers on mount', () => {
  for (const chat of [chatScenes.first.chat, chatScenes.answered.chat]) expect(announcements(chat)).toEqual([])
})

it.each([
  [120, '2:00', '2 minutos'], [80, '1:20', '1 minuto e 20 segundos'], [61, '1:01', '1 minuto e 1 segundo'],
  [60, '1:00', '1 minuto'], [59, '59 s', '59 segundos'], [10, '10 s', '10 segundos'], [1, '1 s', '1 segundo'],
])('writes %i seconds as %s, and says %s', (seconds, written, spoken) => {
  expect(timeText(seconds)).toBe(written)
  expect(timeSpoken(seconds)).toBe(spoken)
})

it('shows the time that came from the app beside the buttons, and in the bar of the closed chat', () => {
  const open = show(proposed.chat), bar = show(proposed.chat, false)
  expect(open.text).toMatch(/Vale a partir da próxima troca\. Tempo para responder 1:20 Aceitar Recusar/)
  expect(bar.text).toContain('1 proposta · 1:20')
  // Asking for the time is possible, and nobody hears it by itself.
  const timer = { name: 'Tempo para responder, 1 minuto e 20 segundos', live: 'off' }
  expect(open.timers).toEqual([timer])
  expect(bar.timers).toEqual([timer])
  // An app that does not count shows no time.
  const still = change(proposed.chat, { timeLeft: undefined })
  expect(show(still).timers).toEqual([])
  expect(show(still, false).text).toMatch(/1 proposta$/)
})

it('shows the hourglass from 10 seconds on, also in the bar', () => {
  for (const opened of [true, false]) {
    expect(show(left(11), opened).seen).not.toContain('lucide-hourglass')
    for (const seconds of [10, 1]) {
      const page = show(left(seconds), opened)
      expect(page.seen).toContain('lucide-hourglass')
      expect(page.text).toContain(seconds + ' s')
    }
  }
})

it('tells the time when the proposal arrives and once more at the last 10 seconds', () => {
  const thinking = chatScenes.working.chat
  const seconds = (from: number, to: number) => Array.from({ length: from - to + 1 }, (_, i) => left(from - i))
  const [first, ...rest] = heard(thinking, ...seconds(80, 1))
  expect(first).toContain('Pulso: de 3º lugar para 2º lugar.')
  expect(first).toContain('Você tem 1 minuto e 20 segundos para responder.')
  expect(rest).toEqual(['Faltam 10 segundos para responder.'])

  // A second can be lost on the way, and the reader hears the one that came.
  expect(heard(left(12), left(11), left(9), left(8), left(7))).toEqual(['Faltam 9 segundos para responder.'])
  expect(heard(left(11), left(1))).toEqual(['Falta 1 segundo para responder.'])
  // With so little time from the start, the first words are enough.
  const late = heard(thinking, ...seconds(8, 1))
  expect(late).toHaveLength(1)
  expect(late[0]).toContain('Você tem 8 segundos para responder.')
  // Another proposal of the same request has its own two.
  const twice = heard(thinking, left(20), left(10), left(9), left(30, 'other'), left(10, 'other'), left(9, 'other'))
  expect(twice.map(words => /Você tem [^.]*|Faltam [^.]*/.exec(words)?.[0])).toEqual([
    'Você tem 20 segundos para responder', 'Faltam 10 segundos para responder',
    'Você tem 30 segundos para responder', 'Faltam 10 segundos para responder'])
})

it.each([
  ['the music moved on', expired.chat, 'O prazo da proposta acabou. A música avançou e nada foi aplicado.'],
  ['the app does not say that it did', expiredInPause.chat,
    'O prazo acabou. A proposta só vale por um tempo porque a música pode avançar. Nada foi aplicado.'],
] as [string, ChatState, string][])('leaves one calm line of an expired proposal when %s', (_, chat, line) => {
  const page = show(chat)
  expect(page.text).toContain(line)
  expect(page.text).toContain('@Pulso em segundo.')
  expect(page).toMatchObject({ timers: [], lists: [], buttons: [] })
  expect(page.seen).toContain('lucide-clock')
  expect(page.seen).not.toMatch(/lucide-(ban|hourglass|triangle)/)
  expect(pending(chat)).toBeUndefined()
  expect(show(chat, false).text).toMatch(/Claude Code · Aprovar antes$/)
  expect(heard(lastSeconds.chat, chat, { ...chat })).toEqual([line])
})
it('keeps the answer of an expired proposal', () => expect(show(expired.chat).text).toContain('Dá para fazer as duas coisas.'))

const free = 'Aplicar o resto não usa sua cota.', paid = 'Enviar de novo refaz o pedido na IA e usa sua cota.'
const tooLate = 'Já começaram ou estão prestes a tocar'

it('allows more height only for the current conflict with songs that started', () => {
  const old = { ...started.chat, turns: [...started.chat.turns, { ...chatScenes.answered.chat.turns[0], id: 'later' }] }
  // The person chooses the height, and only this conflict may take more than that.
  const moreHeight = /aria-label="Conversa"[^>]*max-h-\[60dvh\]/
  for (const chat of [proposed.chat, conflict.chat, old]) expect(show(chat).seen).not.toMatch(moreHeight)
  for (const chat of [started.chat, allStarted.chat]) expect(show(chat).seen).toMatch(moreHeight)
})

it('offers what can still change of a request, and says what each choice costs', () => {
  const page = show(started.chat)
  expect(page.text).toContain('Nada foi aplicado.')
  expect(page.text).toContain(`${free} ${paid}`)
  // The two songs called Lume are two places in the queue.
  expect(page.lists).toEqual([
    { name: tooLate, lines: ['Lume', 'Lume'] },
    { name: 'Ainda dá para mudar', lines: [expect.stringMatching(/^Maré 4ª posição 2ª posição$/)] },
  ])
  const choices = [{ name: 'Aplicar o resto', explained: free }, { name: 'Enviar de novo', explained: paid }]
  expect(page.buttons).toEqual(choices)
  // The order is of the screen, whatever the one that came.
  const problem = { text: 'Nada foi aplicado.', actions: ['sendAgain' as const, 'applyRest' as const] }
  expect(show(change(started.chat, { problem })).buttons).toEqual(choices)
  expect(page.timers).toEqual([])
})

it('offers only to send again when nothing is left, without guessing by the list', () => {
  for (const chat of [allStarted.chat, change(allStarted.chat, { changes: started.chat.turns[0].changes })]) {
    const page = show(chat)
    expect(page.lists).toEqual([{ name: tooLate, lines: ['Lume'] }])
    expect(page.text).toContain('Não dá mais para fazer essas mudanças.')
    expect(page.text).not.toContain(free)
    expect(page.buttons).toEqual([{ name: 'Enviar de novo', explained: paid }])
  }
  // When the person changed the same thing, there is one button too.
  expect(show(conflict.chat).buttons.map(({ name }) => name)).toEqual(['Enviar de novo'])
  // An older request offers nothing.
  const old = { ...started.chat, turns: [...started.chat.turns, { ...chatScenes.answered.chat.turns[0], id: 'later' }] }
  expect(show(old).buttons).toEqual([])
})

it('tells the whole conflict once, and again when more songs started', () => {
  const [all, ...rest] = heard(lastSeconds.chat, started.chat, { ...started.chat })
  expect(rest).toEqual([])
  for (const words of ['Nada foi aplicado.', tooLate + ': Lume, Lume.', 'Ainda dá para mudar',
    'Maré: de 4ª posição para 2ª posição.', free, paid]) expect(all).toContain(words)
  const [again] = heard(started.chat, allStarted.chat)
  for (const words of ['Lume', 'Não dá mais para fazer essas mudanças.', paid]) expect(again).toContain(words)
  expect(again).not.toContain(free)
})
