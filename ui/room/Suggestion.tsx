import type { MouseEvent, ReactNode } from 'react'
import type { RoomAction } from './state'

/** A change the app proposes, faded until the person accepts it. `keys` is true while Tab and Esc answer it. */
export function Suggestion({ id, keys, act, children }: {
  id: string, keys: boolean, act: (action: RoomAction) => void, children: ReactNode
}) {
  // Taking the focus would end a move, and the buttons would change size under the pointer before the click.
  const keepFocus = (event: MouseEvent) => event.preventDefault()
  return <div className="row ghost" role="group" aria-label="Sugestão">
    <div className="grow name">{children}</div>
    <div className="row">
      <button type="button" onMouseDown={keepFocus} onClick={() => act({ type: 'acceptSuggestion', suggestionId: id })}>
        Aceitar{keys && ' · Tab'}</button>
      <button type="button" onMouseDown={keepFocus} onClick={() => act({ type: 'dismissSuggestion', suggestionId: id })}>
        Dispensar{keys && ' · Esc'}</button>
    </div>
  </div>
}
