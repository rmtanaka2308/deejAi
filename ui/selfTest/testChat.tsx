// The chat with the AI over the Sala, in a real page: the keys, the focus and what fits in the window. Part of
// testScreen.tsx. The engine is false: it keeps what was asked, and the test says what comes back.
import { flushSync } from 'react-dom'
import { createRoot } from 'react-dom/client'
import { chatScenes } from '../chat/scenes'
import type { ChatState } from '../chat/state'
import { ChatDock } from '../components/ChatDock'
import type { ChatOperation, ChatPiece } from '../contract.generated'
import { Room } from '../room/Room'
import { manySongs, scenes } from '../room/scenes'
import type { RoomAction, RoomState } from '../room/state'
import { button, soon, type Expect } from './openRoom'
import { focusOn, press } from './testScreen'

const { first, notOpened, working, proposed, done } = chatScenes
const song = (id: string, name: string): ChatPiece => ({ kind: 'song', id, name })
const text = (text: string): ChatPiece => ({ kind: 'text', text })

export function openChat(chat: ChatState, room: RoomState = scenes.playing.state, width = '') {
  const place = document.body.appendChild(document.createElement('div'))
  Object.assign(place.style, { position: 'fixed', inset: '0', width })
  const root = createRoot(place)
  const asked: ChatOperation[] = [], played: RoomAction[] = []
  let accepts = true
  const act = async (action: ChatOperation) => { asked.push(action); return accepts }
  const play = (action: RoomAction) => { played.push(action) }
  function show(change: Partial<ChatState>, sala: Partial<RoomState> = {}) {
    // A whole situation leaves nothing of the last one, as the reason why nothing could be sent.
    chat = 'agents' in change ? change as ChatState : { ...chat, ...change }
    room = { ...room, ...sala }
    flushSync(() => root.render(<ChatDock chat={chat} act={act} room={room}><Room state={room} act={play} /></ChatDock>))
  }
  show({})
  const screen = {
    place, show,
    get chat() {
      const found = place.querySelector<HTMLElement>('section[aria-label="Assistente IA"]')
      if (!found) throw new Error('There is no chat under the Sala')
      return found
    },
    /** The button that opens and closes the chat. */
    get opener() { return button(screen.chat, 'Assistente IA')! },
    get isOpen() { return screen.opener.ariaExpanded === 'true' },
    get field() { return screen.chat.querySelector('textarea')! },
    get options() {
      return [...screen.chat.querySelectorAll('[role="listbox"] [role="option"]')].map(({ textContent }) => textContent!.trim())
    },
    /** What a screen reader was told. */
    get said() { return [...place.querySelectorAll('[role="status"]')].map(({ textContent }) => textContent).join(' ') },
    /** What was asked of the chat since the last time. */
    asked: () => asked.splice(0),
    /** The same of the Sala. */
    played: () => played.splice(0),
    refuse(on: boolean) { accepts = !on },
    /** As Enter does on a button that has the focus. */
    use(name: string) {
      const found = button(screen.chat, name)
      if (!found) throw new Error(`There is no button ${name} in: ${screen.chat.innerText}`)
      focusOn(found)
      flushSync(() => found.click())
    },
    /** As the browser does with each letter, where the cursor is. */
    type(words: string) {
      const { field } = screen
      for (const letter of words) {
        flushSync(() => press(letter))
        field.setRangeText(letter, field.selectionStart, field.selectionEnd, 'end')
        flushSync(() => field.dispatchEvent(new InputEvent('input', { bubbles: true, data: letter, inputType: 'insertText' })))
      }
    },
    key(key: string) { flushSync(() => press(key)) },
    async open() {
      if (!screen.isOpen) flushSync(() => screen.opener.click())
      await soon(() => document.activeElement === screen.field)
      if (document.activeElement !== screen.field) throw new Error('The focus did not go to the field')
    },
    close() { root.unmount(); place.remove() },
  }
  return screen
}
type Screen = ReturnType<typeof openChat>
const same = (one: unknown, other: unknown) => JSON.stringify(one) === JSON.stringify(other)

async function testAutomatic(expect: Expect) {
  const screen = openChat(first.chat, scenes.playing.state, '360px')
  try {
    const room = screen.place.querySelector<HTMLElement>('.room')!
    const toggle = button(room, 'Modo automático')!
    expect(toggle?.ariaPressed === 'false' && /IA conectada.*cota/i.test(room.innerText),
      'automatic mode starts off and explains the cost before use', room.innerText)
    focusOn(toggle)
    toggle.click()
    expect(same(screen.asked(), [{ kind: 'setAutoMode', on: true }]), 'the Sala turns the mode on', room.innerText)
    const autoMode = { on: true }
    screen.show({ autoMode }, { suggestionsOn: false })
    expect(toggle.ariaPressed === 'true' && /ligado/i.test(room.innerText) && !/ordem automática/i.test(room.innerText),
      'only the AI orders, also without suggestions', room.innerText)
    const mashups = Array.from({ length: 20 }, (_, i) => ({
      voiceId: `v${i}`, baseId: `b${i}`, voice: 'Voz'.repeat(25), base: `Base ${i}`, status: 'queued' as const,
    }))
    screen.show({ autoMode: { on: true, mashups } })
    const plan = room.querySelector<HTMLDetailsElement>('.auto-mode details')!
    expect(!screen.isOpen && !plan.open && room.innerText.includes('Faltam 20'),
      'the collapsed plan shows the whole backlog outside chat', room.innerText)
    plan.querySelector('summary')!.click()
    const list = plan.querySelector('ol')!
    expect(list.children.length === 20 && list.scrollHeight > list.clientHeight && list.scrollWidth <= list.clientWidth,
      'all pairs fit a narrow scrollable list', list.innerText)
    screen.show({ autoMode: { on: true, mashups: [{ ...mashups[0], status: 'ready' }, ...mashups.slice(1)] } })
    expect(!screen.isOpen && plan.open && screen.said.includes('Faltam 19') && list.innerText.includes('Pronto'),
      'progress updates without closing the plan or opening chat', screen.said)
    screen.show({ autoMode })
    const round = { ...working.chat.turns[0], automatic: true }
    screen.show({ turns: [round] }, { shuffle: true })
    expect(!screen.isOpen && /trabalhando/i.test(screen.said) && /aleatório/i.test(room.innerText),
      'the closed chat announces work and the Sala keeps shuffle visible', screen.said)
    toggle.click()
    expect(same(screen.asked(), [{ kind: 'setAutoMode', on: false }]), 'the person can stop during work', room.innerText)
    const waiting = 'Limite de rodadas atingido.'
    screen.show({ turns: [], autoMode: { on: true, waiting } })
    expect(/esperando/i.test(room.innerText) && room.innerText.includes(waiting) && toggle === document.activeElement,
      'waiting keeps focus and gives a reason', room.innerText)
    const problem = chatScenes.limit.chat.turns[0].problem!
    screen.show({ autoMode: { on: false, problem } })
    expect(!screen.isOpen && /parado/i.test(room.innerText) && room.innerText.includes(problem.text)
      && room.scrollWidth <= room.clientWidth && !!button(room, 'Trocar de agente'),
      'a narrow Sala gives the quota problem and a way out', room.innerText)
    flushSync(() => button(room, 'Trocar de agente')!.click())
    const models = () => document.querySelector('[role="dialog"][aria-label="Modelo e esforço"]')
    await soon(() => !!models()?.contains(document.activeElement))
    expect(!!models()?.contains(document.activeElement), 'switching from the Sala focuses the model list', screen.chat.innerText)
    screen.key('Escape')
    await soon(() => !models() && document.activeElement === screen.chat.querySelector('[data-slot="chat-model"]'))
    expect(screen.isOpen && document.activeElement === screen.chat.querySelector('[data-slot="chat-model"]'),
      'closing the list returns focus to the model button', document.activeElement?.outerHTML.slice(0, 100))
    screen.use('Assistente IA')
    const change = { ...done.chat.turns[0], automatic: true }
    screen.show({ turns: [change], autoMode })
    await screen.open()
    expect(/Rodada automática/.test(screen.chat.innerText) && !screen.chat.querySelector('[aria-label="Seu pedido"]')
      && screen.chat.querySelector('[aria-label="Mudanças"]')?.textContent?.includes('Pulso') === true,
      'automatic changes are attributed to the AI', screen.chat.innerText)
    screen.use('Desfazer rodada')
    expect(same(screen.asked(), [{ kind: 'undo', turnId: change.id }]), 'undo targets that round', screen.chat.innerText)
    screen.show({ turns: [round] })
    screen.field.focus()
    screen.type('Troque a próxima')
    screen.use('Enviar')
    expect(screen.asked()[0]?.kind === 'send', 'a manual request can interrupt the round', screen.chat.innerText)
  } finally { screen.close() }

  const disconnected = openChat({ ...chatScenes.install.chat,
    autoMode: { on: false, problem: { text: 'Conecte uma IA.', actions: [] } } }, scenes.empty.state)
  try {
    const connect = button(disconnected.place, 'Conectar IA')!
    expect(!disconnected.isOpen && !!connect, 'an empty Sala also offers to connect', disconnected.place.innerText)
    focusOn(connect)
    flushSync(() => connect.click())
    await soon(() => !!document.querySelector('[role="dialog"]')?.contains(document.activeElement))
    expect(!!document.querySelector('[role="dialog"]')?.contains(document.activeElement),
      'the setup guide takes focus', document.activeElement?.outerHTML.slice(0, 100))
    disconnected.key('Escape')
    await soon(() => !document.querySelector('[role="dialog"]') && document.activeElement === connect)
    expect(!document.querySelector('[role="dialog"]') && document.activeElement === connect,
      'Esc returns to the connection button in the Sala', document.activeElement?.outerHTML.slice(0, 100))
  } finally { disconnected.close() }
}

async function testAsking(expect: Expect) {
  const screen = openChat(first.chat)
  expect(!screen.isOpen && !screen.chat.querySelector('textarea')?.checkVisibility(), 'the chat starts closed', screen.chat.innerText)
  const dataTransfer = new DataTransfer()
  dataTransfer.items.add(new File([], 'musica.wav'))
  const over = new DragEvent('dragover', { bubbles: true, cancelable: true, dataTransfer })
  screen.chat.dispatchEvent(over)
  expect(over.defaultPrevented, 'a file dropped on the chat does not take the app away', 'it does')
  await screen.open()
  expect(/áudio/i.test(screen.chat.innerText), 'before the first request, the chat says what goes to the AI', screen.chat.innerText)
  screen.key('Enter')
  screen.type('   ')
  screen.key('Enter')
  expect(!screen.asked().length, 'an empty request is not sent', 'something')
  screen.field.setSelectionRange(0, 3)

  screen.type('Troca @pul')
  expect(same(screen.options.length, 1) && screen.options[0].includes('Pulso'), '@pul finds only the song Pulso', screen.options)
  expect(screen.field.ariaExpanded === 'true' && !!screen.field.getAttribute('aria-activedescendant'),
    'a reader hears that the field has a list and which one is chosen', screen.field.outerHTML)
  screen.key('Enter')
  screen.type('por algo mais pesado')
  expect(screen.field.value === 'Troca @Pulso por algo mais pesado', 'the name stays in the text with the focus after it', screen.field.value)
  expect(!screen.played().length, 'the spaces in the field do not play or pause', 'they do')
  screen.field.dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', shiftKey: true, bubbles: true }))
  expect(!screen.asked().length, 'Shift+Enter does not send', 'it does')
  // This Enter only accepts an accent or a word that the keyboard suggests.
  flushSync(() => screen.field.dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', isComposing: true, bubbles: true })))
  expect(!screen.asked().length, 'Enter in the middle of an accent does not send', 'it does')

  screen.refuse(true)
  screen.key('Enter')
  await soon(() => false, 50)
  expect(screen.field.value.includes('@Pulso'), 'a request that was refused stays in the field', screen.field.value)
  screen.asked()
  screen.refuse(false)
  screen.key('Enter')
  const [sent] = screen.asked()
  expect(same(sent, { kind: 'send', request: [text('Troca '), song('pulso', 'Pulso'), text(' por algo mais pesado')] }),
    'Enter sends the text with the id of the song', sent)
  await soon(() => !screen.field.value)
  expect(!screen.field.value && document.activeElement === screen.field, 'after sending, the field is empty and has the focus', screen.field.value)

  screen.type('Depois @')
  expect(screen.options.length >= 7, '@ alone lists the songs and the changes between them', screen.options)
  screen.key('Escape')
  expect(!screen.options.length && screen.isOpen, 'Esc closes only the list', screen.isOpen ? 'the list stayed' : 'the chat closed')
  screen.key('Escape')
  await soon(() => document.activeElement === screen.opener)
  expect(!screen.isOpen && document.activeElement === screen.opener, 'another Esc closes the chat and the focus goes to its button',
    document.activeElement?.outerHTML)
  await screen.open()
  expect(screen.field.value === 'Depois @', 'the text is still there after closing and opening', screen.field.value)
  screen.close()
}

async function testAnswers(expect: Expect) {
  const screen = openChat(first.chat)
  await screen.open()
  /** With the focus on nothing, the next Space would go to the Sala. */
  async function keeps(when: string) {
    await soon(() => screen.chat.contains(document.activeElement))
    expect(screen.chat.contains(document.activeElement), `${when}, the focus stays in the chat`, document.activeElement?.outerHTML)
  }
  async function use(name: string, wanted: ChatOperation, then: ChatState) {
    screen.use(name)
    const asked = screen.asked()
    expect(same(asked, [wanted]), `${name} asks for ${JSON.stringify(wanted)}`, asked)
    screen.show(then)
    await keeps('after ' + name)
  }
  screen.show(working.chat)
  const heard = screen.said
  const [turn] = working.chat.turns
  screen.show({ turns: [{ ...turn, answer: turn.answer + ' Agora vou' }] })
  expect(screen.said === heard, 'a reader does not hear each piece of the answer', screen.said)
  await use('Parar pedido', { kind: 'stop', turnId: 'turn' }, chatScenes.stopped.chat)
  screen.show(proposed.chat)
  await soon(() => /2º lugar/.test(screen.said))
  expect(/2º lugar/.test(screen.said), 'a reader hears the proposal', screen.said)
  await use('Recusar', { kind: 'decline', turnId: 'turn' }, chatScenes.declined.chat)
  screen.show(proposed.chat)
  await use('Aceitar', { kind: 'accept', proposalId: 'proposal' }, done.chat)
  await soon(() => /Mudança feita/.test(screen.said))
  expect(/Mudança feita/.test(screen.said), 'a reader hears that the change was made', screen.said)
  await use('Desfazer pedido', { kind: 'undo', turnId: 'turn' }, chatScenes.undone.chat)

  // What did not enter is in the way of nothing.
  screen.show(chatScenes.conflict.chat)
  screen.field.focus()
  screen.type('Outra coisa')
  screen.key('Enter')
  const [other] = screen.asked()
  expect(other?.kind === 'send', 'after a conflict, another request can be sent', other)
  await soon(() => !screen.field.value)

  screen.show(proposed.chat)
  screen.field.focus()
  screen.type('E depois')
  screen.key('Enter')
  expect(!screen.asked().length && screen.field.value === 'E depois', 'while a proposal waits, a new request stays in the field', screen.field.value)
  screen.key('Escape')
  expect(!screen.isOpen && /1 proposta/.test(screen.chat.innerText), 'the closed chat tells that a proposal waits', screen.chat.innerText)

  screen.show(first.chat)
  await screen.open()
  const settings = (name: string, value: string) => {
    const choice = [...screen.chat.querySelectorAll('select')].find(({ labels }) => labels![0]?.innerText.includes(name))
    if (!choice) return expect(false, `there is a choice of ${name}`, screen.chat.innerText)
    choice.value = [...choice.options].find(({ text }) => text === value)?.value ?? ''
    choice.dispatchEvent(new Event('change', { bubbles: true }))
  }
  screen.use('Configurar')
  // The agent is chosen with the model, in testModels.tsx.
  expect(screen.chat.querySelectorAll('select').length === 1, 'the settings have only the choice of the changes', screen.chat.innerText)
  settings('Mudanças', 'Aprovar antes')
  const asked = screen.asked()
  expect(same(asked, [{ kind: 'setAskFirst', on: true }]), 'the settings ask to approve first', asked)
  screen.close()
}

/** The time to answer a proposal, and what is left of a request when songs already started (#77). */
async function testDeadline(expect: Expect) {
  const [turn] = proposed.chat.turns, long = chatScenes.long.chat.turns.slice(0, 3)
  const left = (timeLeft: number): Partial<ChatState> => ({ turns: [...long, { ...turn, timeLeft }] })
  const screen = openChat({ ...proposed.chat, ...left(80) })
  /** The time that is on the screen, wherever it is, and its color. */
  function time(written: string) {
    const found = [...screen.chat.querySelectorAll<HTMLElement>('[role="timer"], [role="timer"] *')]
      .filter(element => element.textContent === written && element.checkVisibility()).at(-1)
    const probe = screen.chat.appendChild(document.createElement('i'))
    probe.style.color = 'var(--warning)'
    const warning = getComputedStyle(probe).color
    probe.remove()
    return { there: !!found, warns: !!found && getComputedStyle(found).color === warning }
  }
  const hourglass = () => [...screen.chat.querySelectorAll('.lucide-hourglass')].some(icon => icon.checkVisibility())
  const looks = (written: string, warns: boolean, where: string) => {
    const now = { ...time(written), hourglass: hourglass() }
    expect(same(now, { there: true, warns, hourglass: warns }),
      `${where} shows ${written} ${warns ? 'with the color of a warning and the hourglass' : 'calmly'}`, now)
  }
  looks('1:20', false, 'the bar of the closed chat')
  const barWidth = () => screen.chat.querySelector('strong [role="timer"]')!.getBoundingClientRect().width
  const width = barWidth()
  screen.show(left(10))
  looks('10 s', true, 'the bar of the closed chat')
  expect(barWidth() === width, 'the hourglass does not widen the timer in the bar', [width, barWidth()])
  screen.show(left(9))
  expect(barWidth() === width, 'one digit does not narrow the timer in the bar', [width, barWidth()])
  screen.show(left(80))
  await screen.open()
  looks('1:20', false, 'the open chat')

  // Each second changes only the number: not the buttons, the focus, what was scrolled or what a reader hears.
  /** As Tab does. A window behind the others gives the focus without telling the page. */
  function reach(name: string) {
    const found = button(screen.chat, name)!
    focusOn(found)
    if (!document.hasFocus()) found.dispatchEvent(new FocusEvent('focusin', { bubbles: true }))
  }
  const accept = () => button(screen.chat, 'Aceitar')!, talk = screen.chat.querySelector<HTMLElement>('[aria-label="Conversa"]')!
  reach('Aceitar')
  talk.scrollTop = 0
  talk.dispatchEvent(new Event('scroll'))
  const place = () => { const { left, top } = accept().getBoundingClientRect(); return [left, top].map(Math.round) }
  const before = { place: place(), said: screen.said }
  for (const [seconds, written] of [[79, '1:19'], [59, '59 s'], [11, '11 s'], [10, '10 s'], [9, '9 s'], [1, '1 s']] as const) {
    screen.show(left(seconds))
    looks(written, seconds <= 10, 'the open chat')
    expect(same(place(), before.place), `with ${written} left, the buttons do not move`, [before.place, place()])
    expect(document.activeElement === accept(), `with ${written} left, the focus stays in Aceitar`, document.activeElement?.outerHTML)
    expect(talk.scrollTop === 0, `with ${written} left, the conversation stays where the person was reading`, talk.scrollTop)
    if (seconds > 10) expect(screen.said === before.said, `with ${written} left, a reader hears nothing`, screen.said)
  }
  expect(!screen.asked().length, 'the page never answers by itself', 'it did')

  const inField = (when: string) =>
    expect(document.activeElement === screen.field, `${when}, the focus goes to the field`, document.activeElement?.outerHTML.slice(0, 120))
  screen.show(chatScenes.expired.chat)
  await soon(() => document.activeElement === screen.field)
  inField('when the proposal in focus expires')
  screen.show(proposed.chat)
  screen.key('Escape')
  screen.show(chatScenes.expired.chat)
  await soon(() => false, 50)
  expect(!screen.isOpen && !/1 proposta/.test(screen.chat.innerText), 'a proposal that expires leaves the closed chat closed, with nothing waiting',
    screen.chat.innerText)

  await screen.open()
  screen.show(proposed.chat)
  reach('Recusar')
  screen.show(chatScenes.started.chat)
  await soon(() => document.activeElement === screen.field)
  inField('when a conflict takes the place of the proposal in focus')
  screen.show(proposed.chat)
  screen.type('Depois')
  screen.show(chatScenes.started.chat)
  inField('when a conflict comes while the person writes')
  expect(screen.field.value === 'Depois', 'a conflict does not touch what the person writes', screen.field.value)

  const buttons = [...screen.chat.querySelectorAll<HTMLElement>('[data-slot="chat-turn"] button')]
  expect(same(buttons.map(({ innerText }) => innerText.trim()), ['Aplicar o resto', 'Enviar de novo']),
    'a conflict with something left has two buttons, in this order', buttons.map(({ innerText }) => innerText))
  expect(buttons.every(found => found.getBoundingClientRect().height >= 34), 'they are at least 34 px high',
    buttons.map(found => found.getBoundingClientRect().height))
  expect(!screen.asked().length, 'nothing of a conflict happens by itself', 'something did')
  for (const [name, kind] of [['Aplicar o resto', 'applyRest'], ['Enviar de novo', 'sendAgain']] as const) {
    if (!button(screen.chat, name)) { expect(false, `there is a button ${name}`, screen.chat.innerText); continue }
    screen.use(name)
    const asked = screen.asked()
    expect(same(asked, [{ kind, turnId: 'turn' }]), `${name} asks once for ${kind} of this request`, asked)
  }
  screen.show(done.chat)
  await soon(() => document.activeElement === screen.field)
  inField('after the button of a conflict leaves')
  screen.close()
}

/** What the formatting of an answer needs a page for (#462). */
async function testFormatting(expect: Expect) {
  const [turn] = chatScenes.formatted.chat.turns
  const old = { ...turn, id: 'old' }, last = { ...turn, state: 'working' as const, answer: 'Vou' }
  const wide = { ...turn, answer: `| ${Array(12).fill('Andamento').join(' | ')} |\n|${' --- |'.repeat(12)}\n| ${Array(12).fill('120').join(' | ')} |` }
  const screen = openChat({ ...working.chat, turns: [old, last] }, scenes.playing.state, '320px')
  await screen.open()
  const answers = () => [...screen.chat.querySelectorAll<HTMLElement>('[aria-label="Resposta"]')]

  // Only the answer that grows is drawn again.
  let changed = 0
  const watch = new MutationObserver(all => { changed += all.length })
  watch.observe(answers()[0], { childList: true, subtree: true, characterData: true, attributes: true })
  screen.show({ turns: [{ ...old }, { ...last, answer: 'Vou **olhar' }] })
  await soon(() => false, 50)
  watch.disconnect()
  expect(!changed && answers()[1].innerText.includes('Vou olhar'), 'a piece of an answer changes only that answer', [changed, answers()[1].innerText])

  getSelection()!.selectAllChildren(answers()[0])
  const copied = getSelection()!.toString()
  getSelection()!.removeAllRanges()
  expect(/Ver a fila: o que toca agora/.test(copied) && /Brisa\t9A, 122 BPM\tTroca/.test(copied) && !/[*|●]|---/.test(copied),
    'a copied answer is easy to read', copied)

  screen.show({ turns: [wide] })
  const table = screen.chat.querySelector<HTMLElement>('[data-scrolls]')!, talk = screen.chat.querySelector('[aria-label="Conversa"]')!
  table.scrollLeft = 50
  expect(table.scrollLeft === 50 && talk.scrollWidth <= talk.clientWidth, 'a wide table scrolls inside itself', [table.scrollLeft, talk.scrollWidth, talk.clientWidth])
  screen.close()
}

async function testMentions(expect: Expect) {
  const queue = scenes.playing.state.queue.slice(0, 2)
  const twin = { ...queue[1], id: 'twin' }
  const screen = openChat(first.chat, { ...scenes.playing.state, queue: [...queue, twin] })
  await screen.open()
  function mention(search: string, option: number) {
    screen.type('@' + search)
    for (let i = 0; i < option; ++i) screen.key('ArrowDown')
    screen.key('Enter')
  }
  function sends(wanted: ChatPiece[], when: string) {
    screen.key('Enter')
    const asked = screen.asked()
    expect(same(asked, [{ kind: 'send', request: wanted }]), when, asked)
  }
  const change: ChatPiece = { kind: 'transition', fromId: 'mare', toId: 'brisa', name: 'Maré → Brisa' }

  // The two songs have the same name, and only the id tells them apart.
  screen.type('Tira ')
  mention('lume', 1)
  sends([text('Tira '), song('twin', 'Lume')], 'the second song with the same name goes with its own id')
  await soon(() => !screen.field.value)
  mention('maré → bri', 0)
  sends([change], 'a change of songs goes with the ids of both')
  await soon(() => !screen.field.value)

  // Text before a mention moves it, and a change inside it makes it plain text.
  mention('brisa', 0)
  screen.field.setSelectionRange(0, 0)
  screen.type('Sobe ')
  sends([text('Sobe '), song('brisa', 'Brisa')], 'a mention keeps its song when text enters before it')
  await soon(() => !screen.field.value)
  mention('brisa', 0)
  screen.field.setSelectionRange(3, 3)
  screen.type('x')
  screen.field.setSelectionRange(screen.field.value.length, screen.field.value.length)
  screen.key('Escape')
  if (!screen.isOpen) await screen.open()
  screen.key('Enter')
  const [broken] = screen.asked()
  expect(broken?.kind === 'send' && broken.request.every(({ kind }) => kind === 'text'), 'a name that was changed by hand is only text', broken)
  await soon(() => !screen.field.value)

  // The song leaves the queue before the request leaves the field.
  mention('brisa', 0)
  mention('maré → bri', 0)
  screen.show({}, { queue: [queue[1], twin] })
  const gone = () => (screen.chat.innerText.match(/saiu da fila|não existe mais/gi) ?? []).length
  expect(gone() === 2, 'the song that left and its change of songs are marked', screen.chat.innerText)
  screen.key('Enter')
  expect(!screen.asked().length, 'a request with a song that left is not sent', 'it is')
  await soon(() => /indisponíve/i.test(screen.said))
  expect(/indisponíve/i.test(screen.said), 'a reader hears why it was not sent', screen.said)
  screen.use('Remover Brisa')
  screen.use('Remover Maré → Brisa')
  expect(!screen.field.value.includes('Brisa') && document.activeElement === screen.field, 'removing takes the name out of the text',
    screen.field.value)
  // A song that already played is still in the project.
  mention('maré', 0)
  screen.show({}, { played: [scenes.playing.state.playback!.song], playback: { ...scenes.playing.state.playback!, song: queue[1] }, queue: [twin] })
  expect(!gone(), 'a song that played while the person was writing can still be mentioned', screen.chat.innerText)
  screen.close()
}

async function testNotOpened(expect: Expect) {
  const why = notOpened.chat.failed
  const screen = openChat(notOpened.chat)
  expect(screen.chat.innerText.includes(why), 'the reason is on the screen without opening anything', screen.chat.innerText)
  const reached = [...screen.chat.querySelectorAll<HTMLElement>('*')].filter(({ tabIndex }) => tabIndex >= 0)
  expect(!reached.length, 'nothing in it takes the focus', reached.map(({ outerHTML }) => outerHTML))
  const [name, line] = [...screen.chat.firstElementChild!.children].map(part => part.getBoundingClientRect())
  if (innerWidth >= 1280) expect(line.left >= name.right && line.height < 2 * name.height, 'in a wide window, the name and the reason are in one line', [name, line])
  // In a narrow one, the reason goes under the name.
  screen.place.style.width = '480px'
  const [above, under] = [...screen.chat.firstElementChild!.children].map(part => part.getBoundingClientRect())
  expect(under.top >= above.bottom - 1, 'in a narrow window, the reason is under the name', [above, under])
  screen.place.style.width = ''

  // The Sala has its own place for what a reader hears, still empty.
  await soon(() => screen.said.trim() === why)
  expect(screen.said.trim() === why, 'a reader hears the reason', screen.said)
  let again = 0
  const watch = new MutationObserver(() => { again++ })
  watch.observe(screen.chat, { characterData: true, childList: true, subtree: true })
  screen.show({ turns: [] })
  screen.show({}, { queue: scenes.playing.state.queue.slice(1) })
  await soon(() => false, 50)
  watch.disconnect()
  expect(!again, 'a reader hears it only once', again)

  const dataTransfer = new DataTransfer()
  dataTransfer.items.add(new File([], 'musica.wav'))
  const over = new DragEvent('dragover', { bubbles: true, cancelable: true, dataTransfer })
  screen.chat.dispatchEvent(over)
  expect(over.defaultPrevented, 'a file dropped on it does not take the app away', 'it does')

  // The Sala has the keys as before, and the next project may have a chat.
  focusOn(null)
  screen.key(' ')
  const played = screen.played()
  expect(same(played, [{ type: 'pause' }]), 'Space still pauses the music', played)
  screen.show(first.chat)
  await screen.open()
  screen.close()
}

async function testNarrow(expect: Expect) {
  for (const width of ['', '320px'])
    for (const [name, { chat }] of Object.entries(chatScenes) as [string, { chat: ChatState }][]) {
      const screen: Screen = openChat(chat, manySongs(100), width)
      if (!chat.failed) {
        flushSync(() => screen.opener.click())
        await soon(() => screen.isOpen)
      }
      const at = `${name}, ${width || 'whole window'}`
      const { left, right } = screen.place.getBoundingClientRect(), { top, bottom } = screen.chat.getBoundingClientRect()
      const cut = [...screen.chat.querySelectorAll('*')].filter(element => element.checkVisibility() && !element.closest('[role="status"]'))
        // What is inside a table that scrolls may be out of sight. The place where it scrolls may not.
        .filter(element => !element.parentElement!.closest('[data-scrolls]'))
        .filter(element => {
          const box = element.getBoundingClientRect()
          return box.left < left - 1 || box.right > right + 1 || element.scrollWidth > element.clientWidth + 1 && element.clientWidth > 0 && !element.matches('[data-scrolls]')
        })
      expect(!cut.length, `${at}: nothing in the chat is cut`, cut.map(({ outerHTML }) => outerHTML.slice(0, 120)))
      expect(bottom <= innerHeight + 1, `${at}: the chat ends inside the window`, bottom)
      const field = screen.chat.querySelector('textarea')
      if (field) expect(field.getBoundingClientRect().bottom <= innerHeight + 1, `${at}: the field is in sight`, field.getBoundingClientRect().bottom)
      if (name === 'started' || name === 'allStarted') {
        const talk = screen.chat.querySelector('[aria-label="Conversa"]')!
        const box = talk.getBoundingClientRect()
        const notice = talk.querySelector('[data-slot="chat-line"]')!.getBoundingClientRect()
        const last = [...talk.querySelectorAll('button')].at(-1)!.getBoundingClientRect()
        expect(notice.top >= box.top - 1 && last.bottom <= box.bottom + 1,
          `${at}: the whole warning from Nada foi aplicado to the last button is in sight`, [box.top, notice.top, last.bottom, box.bottom])
      }
      const songs = screen.place.querySelector('.songs')!
      expect(screen.place.querySelector('.room')!.getBoundingClientRect().bottom <= top + 1, `${at}: the chat is under the Sala`, top)
      songs.scrollTop = 200
      expect(songs.clientHeight >= 100 && songs.scrollTop === 200, `${at}: the queue still scrolls`, `${songs.clientHeight} px, at ${songs.scrollTop}`)
      screen.close()
    }
}

export const testChat = {
  automatic: testAutomatic,
  asking: testAsking, answers: testAnswers, deadline: testDeadline, formatting: testFormatting, mentions: testMentions, notOpened: testNotOpened, narrow: testNarrow,
}
