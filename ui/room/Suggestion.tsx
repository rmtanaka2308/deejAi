import { Layers, MoveRight } from 'lucide-react'
import type { MouseEvent, ReactNode } from 'react'
import type { RoomAction } from './state'

const kinds = { transition: { name: 'Transição', icon: MoveRight }, mashup: { name: 'Mashup', icon: Layers } }

/** What the app suggests. It is the first thing in every card with a suggestion. */
export function SuggestionKind({ kind }: { kind: keyof typeof kinds }) {
  const { name, icon: Icon } = kinds[kind]
  return <small className="suggested"><Icon />{name}</small>
}

/** A change the app proposes, faded until the person accepts it. `keys` is true while Tab and Esc answer it. */
export function Suggestion({ id, keys, act, children }: {
  id: string, keys: boolean, act: (action: RoomAction) => void, children: ReactNode
}) {
  // Taking the focus would end a move, and the buttons would change size under the pointer before the click.
  const keepFocus = (event: MouseEvent) => event.preventDefault()
  return <div className="row ghost" role="group" aria-label="Sugestão de transição">
    <div className="grow name"><SuggestionKind kind="transition" />{children}</div>
    <div className="row">
      <button type="button" onMouseDown={keepFocus} onClick={() => act({ type: 'acceptSuggestion', suggestionId: id })}>
        Aceitar{keys && ' · Tab'}</button>
      <button type="button" onMouseDown={keepFocus} onClick={() => act({ type: 'dismissSuggestion', suggestionId: id })}>
        Dispensar{keys && ' · Esc'}</button>
    </div>
  </div>
}
