import { Blend, Music } from 'lucide-react'
import { useLayoutEffect, useRef } from 'react'
import type { Option } from '../chat/draft'
import './theme.css'

/** What can be mentioned, over the conversation. The focus stays in the field, which tells a reader which one is chosen. */
export function ChatOptions({ id, options, active, onChoose }: {
  id: string, options: Option[], active: number, onChoose: (option: Option) => void
}) {
  const list = useRef<HTMLUListElement>(null)
  useLayoutEffect(() => { list.current?.children[active]?.scrollIntoView({ block: 'nearest' }) }, [active, options])
  return <div data-slot="chat-options" className={'absolute inset-x-4 bottom-full z-50 mb-1 max-h-dock-content overflow-y-auto rounded-sm '
    + 'border border-cli-border bg-cli-surface p-1 max-[760px]:inset-x-3'}>
    {!options.length && <p className="px-2 py-1 text-sm text-cli-muted">Nenhum resultado. Tente outro nome.</p>}
    <ul ref={list} id={id} role="listbox" aria-label="Músicas e transições" className="list-none">{options.map((option, i) =>
      <li key={i} id={id + i} role="option" aria-selected={i === active}
        className={'flex cursor-pointer items-center gap-2 rounded-sm px-2 py-1 hover:bg-cli [&_svg]:size-4 [&_svg]:shrink-0 '
          + (i === active ? 'bg-cli text-cli-accent' : '')}
        // The field would lose the focus.
        onMouseDown={event => event.preventDefault()} onClick={() => onChoose(option)}>
        {option.piece.kind === 'song' ? <Music /> : <Blend />}
        <span className="min-w-0 wrap-anywhere"><strong className="font-semibold">{option.piece.name}</strong>
          {option.detail && <span className="text-sm text-cli-muted"> · {option.detail}</span>}</span>
      </li>)}</ul>
  </div>
}
