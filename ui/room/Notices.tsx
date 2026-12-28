import { useState } from 'react'
import type { Notice, RoomAction } from './state'

type Act = { act: (action: RoomAction) => void }

const icons = { info: '', success: '✓ ', warning: '⚠ ', error: '⚠ ' }

/** It works once, because the notice stays until the new state comes, and one more press would undo something else. */
function UndoButton({ act }: Act) {
  const [isPressed, setPressed] = useState(false)
  return <button type="button" data-undo="" aria-disabled={isPressed || undefined} onClick={() => {
    if (isPressed) return
    setPressed(true)
    act({ type: 'undo' })
  }}>Desfazer</button>
}

/** The text is read aloud by the region in Room, so it is not announced here again. */
export function Notices({ notices, canUndo, act }: Act & { notices: Notice[], canUndo: boolean }) {
  if (!notices.length) return null
  return <div className="notices">{notices.map(({ id, tone, text, actions = [] }) =>
    <div className={'row ' + tone} key={id}>
      <span className="name"><span aria-hidden="true">{icons[tone]}</span>{text}</span>
      {canUndo && actions.includes('undo') && <UndoButton act={act} />}
      {actions.includes('retry') &&
        <button type="button" onClick={() => act({ type: 'retryNotice', noticeId: id })}>Tentar de novo</button>}
      {actions.includes('dismiss') &&
        <button type="button" onClick={() => act({ type: 'dismissNotice', noticeId: id })}>Dispensar</button>}
    </div>)}</div>
}
