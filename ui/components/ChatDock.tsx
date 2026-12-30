import { ChevronDown, ChevronUp, Info, PanelBottom, PanelRight, SlidersHorizontal, SquarePen, Terminal, TriangleAlert } from 'lucide-react'
import { memo, useCallback, useEffect, useId, useLayoutEffect, useMemo, useRef, useState, type DragEvent, type KeyboardEvent, type ReactNode, type RefObject } from 'react'
import { flushSync } from 'react-dom'
import { options as mentionable, type Option } from '../chat/draft'
import { fitsBeside, sizeIn, type Area } from '../chat/layout'
import { SettingsButton } from '../chat/setup'
import type { ChatAct, ChatState } from '../chat/state'
import { agentNames, chatAnnouncement, pending, problemText } from '../chat/texts'
import type { ChatAgentKind, ChatLayout, ChatProblemAction } from '../contract.generated'
import { Automatic } from '../room/AutoMode'
import type { RoomState } from '../room/state'
import { Button } from './Button'
import { ChatEdge } from './ChatEdge'
import { ChatField } from './ChatField'
import { ChatInvitation, ChatSettings } from './ChatSetup'
import { ChatLine, ChatTurn, TimeLeft } from './ChatTurn'
import { IconButton } from './IconButton'
import { ChatModels } from './ChatModels'
import { useKeptFocus } from './useKeptFocus'
import { SetupWindow, useSetup, type Setup } from './SetupWindow'
import './theme.css'

/**
 * The Sala, in `children`, with the chat under it or beside it. Without a chat, only the Sala. `room` tells what can be
 * mentioned. `opened` is how it starts: in the app, closed. A chat that did not open leaves only the reason there.
 * The settings are here too, because only the chat has something to set, and the Sala has their button.
 */
export function ChatDock({ chat, act, room: { playback, played, queue }, opened = false, children }: {
  chat?: ChatState, act: ChatAct, room: RoomState, opened?: boolean, children: ReactNode
}) {
  const song = playback?.song, to = playback?.mix?.to, stopped = playback?.state === 'stopped'
  // The position of the song changes all the time, and nothing here depends on it.
  const options = useMemo(() => mentionable({ playback, played, queue }), [song, to, stopped, played, queue])
  const [open, setOpen] = useState(opened)
  /** Where the focus goes when the window closes: the gear that opened it, or what the person was writing. */
  const place = useRef<HTMLDivElement>(null), fromGear = useRef(false)
  const setup = useSetup(chat, act, () => {
    fromGear.current = false
    setOpen(true)
  })
  const { view: { settings }, openSettings } = setup
  if (settings) fromGear.current = true
  else if (setup.view.guide) fromGear.current = false
  const button = useMemo(() => ({ isOpen: settings, open: openSettings }), [settings, openSettings])
  return <SettingsButton value={button}>
    {chat ? <Dock ref={place} chat={chat} options={options} act={act} open={open} setOpen={setOpen} setup={setup}>{children}</Dock> : children}
    <SetupWindow setup={setup} agents={chat?.agents ?? []} returnTo={() => {
      const field = place.current?.querySelector<HTMLElement>('[data-slot="chat"] textarea')
      return !fromGear.current && field?.checkVisibility() ? field : document.querySelector<HTMLElement>('[data-settings]')
    }} />
  </SettingsButton>
}

/** The same elements in both places, so moving the chat loses nothing of it or of the Sala. */
function Dock({ chat, options, act, open, setOpen, setup, children, ref: dock }: {
  chat: ChatState, options: Option[], act: ChatAct, open: boolean, setOpen: (open: boolean) => void, setup: Setup, children: ReactNode
  ref: RefObject<HTMLDivElement | null>
}) {
  /** From here on the page knows it best, and the app only keeps it for the next time. */
  const [layout, setLayout] = useState<ChatLayout>(chat.layout ?? { place: 'bottom' })
  const [area, setArea] = useState<Area>({ width: 0, height: 0 })
  useLayoutEffect(() => {
    const measure = () => setArea({ width: dock.current!.clientWidth, height: dock.current!.clientHeight })
    const watch = new ResizeObserver(measure)
    watch.observe(dock.current!)
    measure()
    return () => watch.disconnect()
  }, [])
  const keep = useCallback((next: ChatLayout) => {
    setLayout(next)
    void act({ kind: 'setLayout', layout: next })
  }, [act])
  /** Always the same function, or the chat would be drawn with the Sala. */
  const now = useRef(setup)
  now.current = setup
  const connect = useCallback(() => now.current.connect(), [])
  const connectFromRoom = useCallback((button: HTMLButtonElement) => now.current.connect(button), [])
  const [listed, setListed] = useState<ChatAgentKind>()
  const { agent, agents, autoMode, failed } = chat
  const choose = useCallback((action: ChatProblemAction) => {
    const other = action === 'switchAgent' && agents.find(one => one.agent !== agent && one.ready)
    setOpen(true)
    setListed(other ? other.agent : agent)
  }, [agents, agent, setOpen])
  const last = chat.turns.at(-1)
  const working = !!last?.automatic && last.state === 'working'
  const retrying = working && last.retrying ? problemText(last.retrying) : undefined
  const connected = agents.some(one => one.agent === agent && one.ready)
  const automatic = useMemo(() => ({ mode: autoMode, working, retrying, connected, failed, act, connect: connectFromRoom, choose }),
    [autoMode, working, retrying, connected, failed, act, connectFromRoom, choose])
  const beside = open && !chat.failed && layout.place === 'side' && fitsBeside(area)
  // It has no data-slot, because the reset of theme.css would reach the Sala.
  return <div ref={dock} className={'flex h-dvh ' + (beside ? 'flex-row' : 'flex-col')}>
    <Automatic value={automatic}>{children}</Automatic>
    {chat.failed ? <NotOpened why={chat.failed} />
      : <Chat chat={chat} options={options} act={act} day={new Date().toDateString()} open={open} setOpen={setOpen}
        listed={listed} setListed={setListed} onChoose={choose}
        beside={beside} area={area} layout={layout} keep={keep} verifying={setup.unsure} connect={connect} openGuide={setup.openGuide} giveUp={setup.giveUp} />}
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
const Chat = memo(function Chat({ chat, options, act, day, open, setOpen, listed, setListed, onChoose, beside, area, layout, keep, verifying, connect, openGuide, giveUp }: {
  chat: ChatState, options: Option[], act: ChatAct, day: string, open: boolean, setOpen: (open: boolean) => void
  listed?: ChatAgentKind, setListed: (agent?: ChatAgentKind) => void, onChoose: (action: ChatProblemAction) => void
  beside: boolean, area: Area, layout: ChatLayout, keep: (layout: ChatLayout) => void
  /** The app does not know yet whether the AI is ready. `connect` waits for that, and then helps with what is missing. */
  verifying: boolean, connect: () => void, openGuide: (agent: ChatAgentKind) => void, giveUp: () => void
}) {
  const { agents, agent, askFirst, blocked, refusal, warning, turns } = chat
  const [settings, setSettings] = useState(false)
  /** The person tried to send while it was not possible, and then the reason is written. */
  const [tried, setTried] = useState<string>()
  const opener = useRef<HTMLButtonElement>(null), panel = useRef<HTMLDivElement>(null)
  const id = useId()
  const current = agents.find(a => a.agent === agent), ready = !!current?.ready, gone = ready ? current.modelProblem : undefined
  const enter = useCallback(() => (panel.current!.querySelector<HTMLElement>('textarea') ?? panel.current!.querySelector('button'))?.focus(), [])
  const [spoken, say] = useAnnouncement(chat)
  const talk = useReading(chat, open, beside)
  const place = beside ? 'side' : 'bottom', size = sizeIn(place, area, beside ? layout.width : layout.height)

  function show(next: boolean) {
    flushSync(() => {
      setOpen(next)
      setSettings(false)
      setListed(undefined)
    })
    // Who closes it is not waiting for the AI any more.
    if (!next) giveUp()
    if (next) enter()
    else opener.current!.focus()
  }
  function onKeyDown(event: KeyboardEvent) {
    if (event.key !== 'Escape' || event.defaultPrevented || !open) return
    event.preventDefault()
    show(false)
  }
  function move() {
    keep({ ...layout, place: beside ? 'bottom' : 'side' })
    say(beside ? 'Chat embaixo.' : 'Chat ao lado.')
  }
  const last = turns.at(-1)
  const timeLeft = last?.state === 'proposed' ? last.timeLeft : undefined
  const started = last?.state === 'conflict' && last.started?.length
  const waiting = !open && pending(chat)
  const waitingTone = last?.state === 'conflict' || last?.state === 'failed' ? 'text-warning' : 'text-cli-accent'
  const offersNew = last?.problem?.actions.includes('newConversation')
  return <section data-slot="chat" aria-label="Assistente IA" onKeyDown={onKeyDown} onDragOver={onDragOver} {...useKeptFocus(enter)}
    // As a minimum, what has to be in sight can still take more height than the person chose.
    style={!open ? undefined : beside ? { width: size } : { minHeight: size }}
    className={'relative flex shrink-0 flex-col border-cli-line bg-cli font-mono text-base text-foreground ' + (beside ? 'border-l' : 'border-t')}>
    {open && <ChatEdge place={place} area={area} size={size}
      onSize={size => keep({ ...layout, [beside ? 'width' : 'height']: size })} />}
    <div className={'@container shrink-0 ' + (open ? 'border-b border-cli-line' : '')}>
      <div className="mx-auto flex min-h-dock-bar max-w-[96ch] flex-wrap items-center gap-x-2 px-4 max-[760px]:px-3">
        <Button ref={opener} variant="cliGhost" aria-expanded={open} aria-controls={id} onClick={() => show(!open)}>
          <Terminal className="text-cli-accent" />Assistente IA
          {open ? <ChevronDown className="text-cli-muted" /> : <ChevronUp className="text-cli-muted" />}</Button>
        {waiting ? <strong className={'flex min-w-0 items-center gap-2 text-sm font-semibold wrap-anywhere ' + waitingTone}>
          <span aria-hidden="true">●</span>{waiting}{timeLeft !== undefined && ' ·'}
          {timeLeft !== undefined && <TimeLeft seconds={timeLeft} />}</strong>
          : agent && <span className={'min-w-0 text-sm text-cli-muted wrap-anywhere ' + (open ? 'flex-1 @max-[440px]:hidden' : '')}>
            {agentNames[agent]}
            {!open && <span className="max-[540px]:hidden"> · {askFirst ? 'Aprovar antes' : 'Aplicar direto'}</span>}</span>}
        {open && <div className="ml-auto flex gap-1">
          {agent && turns.length > 0 && !offersNew && <IconButton variant="cliGhost" icon={SquarePen} name="Conversa nova" onClick={() => act({ kind: 'newConversation' })} />}
          {agent && <IconButton variant="cliGhost" icon={SlidersHorizontal} name="Configurar" aria-expanded={settings} onClick={() => setSettings(!settings)} />}
          <IconButton variant="cliGhost" icon={beside ? PanelBottom : PanelRight} name={beside ? 'Pôr o chat embaixo' : 'Pôr o chat ao lado'}
            blocked={beside || fitsBeside(area) ? undefined : 'Pôr o chat ao lado · Alargue a janela para caber'}
            // Who is writing goes on writing.
            onMouseDown={event => event.preventDefault()} onClick={move} />
        </div>}
      </div>
    </div>
    <div ref={panel} id={id} hidden={!open} className={open ? '@container flex flex-auto flex-col' : undefined}>
      {settings && <ChatSettings chat={chat} act={act} />}
      <div className="mx-auto flex w-full max-w-[96ch] flex-auto flex-col">
        <div {...talk} role="group" aria-label="Conversa" tabIndex={turns.length ? 0 : undefined}
          className={'flex flex-col gap-2 overflow-y-auto px-4 py-2 max-[760px]:px-3 ' + (started && !beside ? 'max-h-[60dvh] flex-auto' : 'min-h-0 flex-1 basis-0')}>
          {turns.map(turn => <ChatTurn key={turn.id} agent={agent} turn={turn} last={turn === last} day={day} act={act} onChoose={onChoose} onEnter={connect} />)}
          {!ready ? <ChatInvitation verifying={verifying} onConnect={connect} /> : !turns.length && <div className="flex flex-col gap-1 rounded-sm border border-cli-border bg-cli-surface px-3 py-2">
            <span className="text-sm font-semibold text-cli-accent">{agentNames[agent!]}</span>
            <ChatLine icon={Info} look="text-cli-muted">
              {agent === 'openrouter'
                ? 'Ao enviar, a conversa, nomes das músicas, análise, fila, transições e resultados de ferramentas serão enviados ao OpenRouter e aos provedores do modelo. O áudio fica no computador. Só modelos gratuitos (:free) com ferramentas, padrão openrouter/free, sem esforço.'
                : `Ao enviar, o ${agentNames[agent!]} recebe nomes das músicas, análise, fila e transições. O áudio fica no computador.`}</ChatLine>
          </div>}
        </div>
        {(warning || refusal || gone || tried === blocked && blocked) && <div className="flex flex-col gap-1 px-4 pb-2 text-sm max-[760px]:px-3">
          {warning && <ChatLine icon={TriangleAlert} look="text-warning">{problemText(warning)}</ChatLine>}
          {gone && <div className="flex flex-wrap items-center gap-x-3 gap-y-1">
            <ChatLine icon={TriangleAlert} look="text-warning">{problemText(gone)}</ChatLine>
            <Button variant="cliOutline" onClick={() => onChoose('chooseModel')}>Trocar de modelo</Button>
          </div>}
          {(refusal ?? (!gone && tried === blocked && blocked)) && <ChatLine icon={TriangleAlert} look="text-warning">{refusal ?? blocked!}</ChatLine>}
        </div>}
      </div>
      <ChatField chat={chat} options={options} act={act} onNotReady={ready ? undefined : () => {
        if (verifying) say('Verificando…')
        connect()
      }} onBlocked={reason => {
        setTried(reason)
        say(reason)
      }}><ChatModels chat={chat} act={act} listed={listed} setListed={setListed} say={say} openGuide={openGuide} /></ChatField>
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

/**
 * Keeps the end of the conversation in sight while it gets longer, unless the person went back to read. Then the line at
 * the top is the one that stays, also when another width breaks the lines in other places.
 */
function useReading(chat: ChatState, open: boolean, beside: boolean) {
  const ref = useRef<HTMLDivElement>(null), atEnd = useRef(true), empty = useRef(true)
  /** The line at the top, and how much of it is already above. */
  const reading = useRef<{ line: Element, part: number }>(undefined)
  empty.current = !chat.turns.length
  const stay = useCallback(() => {
    const box = ref.current!, { line, part } = reading.current ?? {}
    if (!box.clientHeight || empty.current) return
    if (atEnd.current) box.scrollTop = box.scrollHeight
    else if (line?.isConnected) {
      const { top, height } = line.getBoundingClientRect()
      box.scrollTop += top + height * part! - box.getBoundingClientRect().top
    }
  }, [])
  useLayoutEffect(stay, [beside, stay])
  useEffect(() => {
    const watch = new ResizeObserver(stay)
    watch.observe(ref.current!)
    return () => watch.disconnect()
  }, [stay])
  useLayoutEffect(() => { atEnd.current = true }, [chat.turns.length, open])
  useLayoutEffect(() => {
    const box = ref.current!
    // Without a conversation, what is there starts at its beginning.
    if (atEnd.current && chat.turns.length) box.scrollTop = box.scrollHeight
  }, [chat, open])
  return { ref, onScroll() {
    const box = ref.current!, { scrollHeight, scrollTop, clientHeight } = box
    atEnd.current = scrollHeight - scrollTop - clientHeight < 8
    if (atEnd.current) return
    const edge = box.getBoundingClientRect().top
    for (const line of box.querySelectorAll('p, li, tr, pre, h3, h4, h5, h6')) {
      const { top, bottom, height } = line.getBoundingClientRect()
      if (bottom <= edge + 1) continue
      reading.current = { line, part: (edge - top) / height }
      break
    }
  } }
}
