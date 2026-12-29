import { ArrowUp, CircleStop, LoaderCircle, TriangleAlert, X } from 'lucide-react'
import { useId, useRef, useState, type KeyboardEvent, type ReactNode } from 'react'
import { flushSync } from 'react-dom'
import { isThere, mention, nothing, pieces, remove, rewrite, search, searched, type Draft, type Option } from '../chat/draft'
import type { ChatAct, ChatState } from '../chat/state'
import { ChatLine } from './ChatTurn'
import { ChatOptions } from './ChatOptions'
import { IconButton } from './IconButton'
import { Textarea } from './Textarea'
import './theme.css'

/**
 * Where the person writes. `options` is what can be mentioned now. `onBlocked` hears why nothing was sent, when the
 * person tries it anyway. `onNotReady` is there while no AI can answer, and then takes the place of sending.
 * `children` starts the line under the field.
 */
export function ChatField({ chat, options, act, onBlocked, onNotReady, children }: {
  chat: ChatState, options: Option[], act: ChatAct, onBlocked: (reason: string) => void, onNotReady?: () => void, children?: ReactNode
}) {
  const [draft, setDraft] = useState(nothing)
  const [cursor, setCursor] = useState(0)
  const [active, setActive] = useState(0)
  /** The @ whose list the person closed. */
  const [closed, setClosed] = useState<number>()
  const [submitting, setSubmitting] = useState(false)
  const field = useRef<HTMLTextAreaElement>(null), sending = useRef(false)
  const reason = useId(), list = useId()
  const last = chat.turns.at(-1)
  const gone = draft.mentions.filter(({ piece }) => !isThere(piece, options))
  // What is missing has a way out, and the button leads to it.
  const blocked = onNotReady ? undefined : chat.blocked ?? (gone.length ? 'O pedido cita algo indisponível. Tire do texto para enviar.' : undefined)

  const looking = searched(draft, cursor)
  const found = looking && looking.at !== closed ? search(options, looking.words) : undefined
  // With more words after it and nothing found, the @ was only text.
  const listed = found && (found.length || !/\s/.test(looking!.words)) ? found : undefined
  const chosen = listed && Math.min(active, listed.length - 1)

  function write(next: Draft, at: number) {
    flushSync(() => {
      setDraft(next)
      setCursor(at)
      setActive(0)
    })
    field.current!.focus()
    field.current!.setSelectionRange(at, at)
  }
  function choose({ piece }: Option) {
    const next = mention(draft, looking!, piece)
    write(next.draft, next.cursor)
  }
  async function send() {
    if (!draft.text.trim() || sending.current) return
    if (onNotReady) return onNotReady()
    if (blocked) return onBlocked(blocked)
    sending.current = true
    setSubmitting(true)
    const sent = await act({ kind: 'send', request: pieces(draft) })
    sending.current = false
    setSubmitting(false)
    // What was written in the meantime stays.
    if (!sent) return
    setDraft(now => now.text.startsWith(draft.text) ? rewrite(now, now.text.slice(draft.text.length), 0) : now)
    setClosed(undefined)
  }
  function onKeyDown(event: KeyboardEvent) {
    // While an accent or a suggested word is open, the keys are for it.
    if (event.nativeEvent.isComposing) return
    const step = { ArrowDown: 1, ArrowUp: -1 }[event.key]
    if (listed && event.key === 'Escape') setClosed(looking!.at)
    else if (listed?.length && step) setActive((chosen! + step + listed.length) % listed.length)
    else if (event.key !== 'Enter' || event.shiftKey) return
    else if (listed?.length) choose(listed[chosen!])
    else void send()
    event.preventDefault()
  }
  return <div data-slot="chat-field" className="flex flex-col">
    {gone.length > 0 && <div className="mx-auto flex w-full max-w-[96ch] flex-col gap-1 px-4 pb-2 text-sm max-[760px]:px-3">
      {gone.map(one => <div key={one.at} className="flex items-center gap-2">
        <ChatLine icon={TriangleAlert} look="text-warning">
          {one.piece.name + (one.piece.kind === 'song' ? ' saiu da fila.' : ' não existe mais.')}</ChatLine>
        <IconButton variant="cliGhost" icon={X} name={'Remover ' + one.piece.name} onClick={() => write(remove(draft, one), one.at)} />
      </div>)}
    </div>}
    <div className="border-y border-cli-line">
      <div className="relative mx-auto flex max-w-[96ch] items-center gap-2 px-4 py-1 max-[760px]:px-3">
        {listed && <ChatOptions id={list} options={listed} active={chosen!} onChoose={choose} />}
        <span aria-hidden="true" className={'select-none font-semibold ' + (blocked ? 'text-cli-muted' : 'text-cli-accent')}>&gt;</span>
        <Textarea variant="cli" ref={field} aria-label="Pedido" placeholder="Peça uma mudança · @ para citar" value={draft.text}
          aria-describedby={blocked && reason} {...listed && {
            role: 'combobox', 'aria-haspopup': 'listbox', 'aria-autocomplete': 'list', 'aria-expanded': true, 'aria-controls': list,
            'aria-activedescendant': listed.length ? list + chosen : undefined,
          }} onKeyDown={onKeyDown} onSelect={({ currentTarget }) => setCursor(currentTarget.selectionStart)}
          onChange={({ target }) => {
            const next = rewrite(draft, target.value, target.selectionStart)
            // Another @ in the same place has its own list.
            if (searched(next, target.selectionStart)?.at !== closed) setClosed(undefined)
            setDraft(next)
            setCursor(target.selectionStart)
            setActive(0)
          }} />
        {last?.state === 'working' && !last.automatic
          ? <IconButton key="stop" icon={CircleStop} name="Parar pedido" variant="cliOutline" onClick={() => act({ kind: 'stop', turnId: last.id })} />
          : <IconButton key="send" icon={ArrowUp} name="Enviar" variant="cli" blocked={blocked} onClick={send} />}
      </div>
    </div>
    <div className="mx-auto flex w-full max-w-[96ch] flex-wrap items-center justify-between gap-x-3 gap-y-1 px-4 py-1 text-sm text-cli-muted max-[760px]:px-3">
      <span className="flex min-w-0 flex-wrap items-center gap-x-2 wrap-anywhere">
        {children}
        <span className={'shrink-0 ' + (chat.askFirst ? 'text-success' : '')}>{chat.askFirst ? '⏸ aprovar antes' : '▸ aplicar direto'}</span>
        {submitting && <span className="inline-flex items-center gap-1 text-cli-accent [&_svg]:size-4 [&_svg]:[animation:turn_var(--motion-turn)]">
          <LoaderCircle />enviando…</span>}
      </span>
      <span className="@max-[540px]:hidden">@ citar · Enter enviar · Esc fechar</span>
    </div>
    {blocked && <span hidden id={reason}>{blocked}</span>}
  </div>
}
