import { ChevronDown, ChevronUp, Info, SlidersHorizontal, SquarePen, Terminal, TriangleAlert } from 'lucide-react'
import { memo, useCallback, useEffect, useId, useLayoutEffect, useMemo, useRef, useState, type DragEvent, type KeyboardEvent, type ReactNode, type SyntheticEvent } from 'react'
import { flushSync } from 'react-dom'
import { options as mentionable, type Option } from '../chat/draft'
import type { ChatAct, ChatState } from '../chat/state'
import { agentNames, chatAnnouncement, pending, problemText } from '../chat/texts'
import type { RoomState } from '../room/state'
import { Button } from './Button'
import { ChatField } from './ChatField'
import { ChatSettings, ChatSetup } from './ChatSetup'
import { ChatLine, ChatTurn, TimeLeft } from './ChatTurn'
import { IconButton } from './IconButton'
import './theme.css'

/**
 * The Sala, in `children`, with the chat in a footer under it. Without a chat, only the Sala. `room` tells what can be
 * mentioned. `opened` is how it starts: in the app, closed. A chat that did not open leaves only the reason there.
 */
export function ChatDock({ chat, act, room: { playback, played, queue }, opened = false, children }: {
  chat?: ChatState, act: ChatAct, room: RoomState, opened?: boolean, children: ReactNode
}) {
  const song = playback?.song, to = playback?.mix?.to, stopped = playback?.state === 'stopped'
  // The position of the song changes all the time, and nothing here depends on it.
  const options = useMemo(() => mentionable({ playback, played, queue }), [song, to, stopped, played, queue])
  if (!chat) return children
  // It has no data-slot, because the reset of theme.css would reach the Sala.
  return <div className="flex h-dvh flex-col">
    {children}
    {chat.failed ? <NotOpened why={chat.failed} />
      : <Chat chat={chat} options={options} act={act} opened={opened} day={new Date().toDateString()} />}
  </div>
}

/** Only the Sala takes files. Here the browser would leave the app to open them. */
function onDragOver(event: DragEvent) {
  if (!event.dataTransfer.types.includes('Files')) return
  event.preventDefault()
  event.dataTransfer.dropEffect = 'none'
}

/** There is nothing to do with it here, so nothing in it takes the focus. */
function NotOpened({ why }: { why: string }) {
  const [spoken, say] = useState('')
  // Readers tell what changes in a place that is already on the page.
  useEffect(() => say(why), [why])
  return <section data-slot="chat" aria-label="Assistente IA" onDragOver={onDragOver}
    className="relative shrink-0 border-t border-cli-line bg-cli font-mono text-base text-foreground">
    <div className="mx-auto flex min-h-dock-bar max-w-[106ch] flex-wrap items-center gap-x-6 px-4 py-1 max-[760px]:px-3">
      <span className="flex items-center gap-2 text-sm font-semibold text-cli-muted [&_svg]:size-4"><Terminal />Assistente IA</span>
      <ChatLine icon={TriangleAlert} look="text-sm text-warning">{why}</ChatLine>
    </div>
    <p role="status" className="sr-only">{spoken}</p>
  </section>
}

/** The Sala draws many times per second, and the chat only when something in it changes. */
const Chat = memo(function Chat({ chat, options, act, opened, day }: {
  chat: ChatState, options: Option[], act: ChatAct, opened: boolean, day: string
}) {
  const { agents, agent, askFirst, blocked, refusal, warning, turns } = chat
  const [open, setOpen] = useState(opened)
  const [settings, setSettings] = useState(false)
  /** The person tried to send while it was not possible, and then the reason is written. */
  const [tried, setTried] = useState<string>()
  const opener = useRef<HTMLButtonElement>(null), panel = useRef<HTMLDivElement>(null), agentChoice = useRef<HTMLSelectElement>(null)
  const id = useId()
  const ready = agents.some(a => a.agent === agent && a.ready)
  const enter = useCallback(() => (panel.current!.querySelector<HTMLElement>('textarea') ?? panel.current!.querySelector('button'))?.focus(), [])
  const [spoken, say] = useAnnouncement(chat)
  const talk = useEnd(chat, open)

  function show(next: boolean) {
    flushSync(() => {
      setOpen(next)
      setSettings(false)
    })
    if (next) enter()
    else opener.current!.focus()
  }
  const switchAgent = useCallback(() => {
    flushSync(() => setSettings(true))
    agentChoice.current!.focus()
  }, [])
  function onKeyDown(event: KeyboardEvent) {
    if (event.key !== 'Escape' || event.defaultPrevented || !open) return
    event.preventDefault()
    show(false)
  }
  const last = turns.at(-1)
  const timeLeft = last?.state === 'proposed' ? last.timeLeft : undefined
  const started = last?.state === 'conflict' && last.started?.length
  const waiting = !open && pending(chat)
  const waitingTone = last?.state === 'conflict' || last?.state === 'failed' ? 'text-warning' : 'text-cli-accent'
  const offersNew = last?.problem?.actions.includes('newConversation')
  return <section data-slot="chat" aria-label="Assistente IA" onKeyDown={onKeyDown} onDragOver={onDragOver} {...useKeptFocus(enter)}
    className="relative shrink-0 border-t border-cli-line bg-cli font-mono text-base text-foreground">
    <div className={open ? 'border-b border-cli-line' : undefined}>
      <div className="mx-auto flex min-h-dock-bar max-w-[96ch] flex-wrap items-center gap-x-2 px-4 max-[760px]:px-3">
        <Button ref={opener} variant="cliGhost" aria-expanded={open} aria-controls={id} onClick={() => show(!open)}>
          <Terminal className="text-cli-accent" />Assistente IA
          {open ? <ChevronDown className="text-cli-muted" /> : <ChevronUp className="text-cli-muted" />}</Button>
        {waiting ? <strong className={'flex min-w-0 items-center gap-2 text-sm font-semibold wrap-anywhere ' + waitingTone}>
          <span aria-hidden="true">●</span>{waiting}{timeLeft !== undefined && ' ·'}
          {timeLeft !== undefined && <TimeLeft seconds={timeLeft} />}</strong>
          : agent && <span className={'min-w-0 text-sm text-cli-muted wrap-anywhere ' + (open ? 'flex-1' : '')}>
            {agentNames[agent]}
            {!open && <span className="max-[540px]:hidden"> · {askFirst ? 'Aprovar antes' : 'Aplicar direto'}</span>}</span>}
        {open && agent && <div className="flex gap-1">
          {turns.length > 0 && !offersNew && <IconButton variant="cliGhost" icon={SquarePen} name="Conversa nova" onClick={() => act({ kind: 'newConversation' })} />}
          <IconButton variant="cliGhost" icon={SlidersHorizontal} name="Configurar" aria-expanded={settings} onClick={() => setSettings(!settings)} />
        </div>}
      </div>
    </div>
    <div ref={panel} id={id} hidden={!open}>
      {settings && <ChatSettings ref={agentChoice} chat={chat} act={act} />}
      <div className="mx-auto flex max-w-[96ch] flex-col">
        <div {...talk} role="group" aria-label="Conversa" tabIndex={turns.length ? 0 : undefined}
          className={'flex flex-col gap-2 overflow-y-auto px-4 py-2 max-[760px]:px-3 ' + (started ? 'max-h-[60dvh]' : 'max-h-dock-content')}>
          {turns.map(turn => <ChatTurn key={turn.id} turn={turn} last={turn === last} day={day} act={act} onSwitch={switchAgent} />)}
          {!ready ? <ChatSetup chat={chat} act={act} /> : !turns.length && <div className="flex flex-col gap-1 rounded-sm border border-cli-border bg-cli-surface px-3 py-2">
            <span className="text-sm font-semibold text-cli-accent">{agentNames[agent!]}</span>
            <ChatLine icon={Info} look="text-cli-muted">
              {`Ao enviar, o ${agentNames[agent!]} recebe nomes das músicas, análise, fila e transições. O áudio fica no computador.`}</ChatLine>
          </div>}
        </div>
        {(warning || refusal || tried === blocked && blocked) && <div className="flex flex-col gap-1 px-4 pb-2 text-sm max-[760px]:px-3">
          {warning && <ChatLine icon={TriangleAlert} look="text-warning">{problemText(warning)}</ChatLine>}
          {(refusal ?? (tried === blocked && blocked)) && <ChatLine icon={TriangleAlert} look="text-warning">{refusal ?? blocked!}</ChatLine>}
        </div>}
      </div>
      {agent && <ChatField chat={chat} options={options} act={act} onBlocked={reason => {
        setTried(reason)
        say(reason)
      }} />}
    </div>
    <p role="status" className="sr-only">{spoken}</p>
  </section>
})

/** What a reader hears when something happens in the chat, also while it is closed. */
function useAnnouncement(chat: ChatState) {
  const [spoken, setSpoken] = useState('')
  // Readers skip a text equal to the last one, so a repeated one gains an invisible difference.
  const say = useCallback((text: string) => setSpoken(last => last === text ? text + '\u00a0' : text), [])
  const before = useRef<ChatState | null>(null)
  useLayoutEffect(() => {
    // On mount only a pending choice is new, not the history or the agent connection.
    const last = chat.turns.at(-1)
    const choice = last?.state === 'proposed' || last?.state === 'conflict' && last.started?.length
    const previous = before.current ?? (choice ? { ...chat, turns: chat.turns.slice(0, -1) } : chat)
    const text = chatAnnouncement(previous, chat)
    before.current = chat
    if (text) say(text)
  }, [chat, say])
  return [spoken, say] as const
}

/** Keeps the end of the conversation in sight while it gets longer, unless the person went back to read. */
function useEnd(chat: ChatState, open: boolean) {
  const ref = useRef<HTMLDivElement>(null), atEnd = useRef(true)
  useLayoutEffect(() => { atEnd.current = true }, [chat.turns.length, open])
  useLayoutEffect(() => {
    const box = ref.current!
    // Without a conversation, what is there starts at its beginning.
    if (atEnd.current && chat.turns.length) box.scrollTop = box.scrollHeight
  }, [chat, open])
  return { ref, onScroll() {
    const { scrollHeight, scrollTop, clientHeight } = ref.current!
    atEnd.current = scrollHeight - scrollTop - clientHeight < 8
  } }
}

/** Most buttons leave when they are used. With the focus on nothing, the next Space would pause the music. */
function useKeptFocus(enter: () => void) {
  const focused = useRef<Element>(null)
  useLayoutEffect(() => {
    if (!focused.current || focused.current.isConnected) return
    focused.current = null
    enter()
  })
  const keep = (_: SyntheticEvent) => { focused.current = document.activeElement }
  return { onFocus: keep, onClick: keep, onBlur() { focused.current = null } }
}
