import type { Notice, RoomAction } from './state'

const icons = { info: '', success: '✓ ', warning: '⚠ ', error: '⚠ ' }

/** The text is read aloud by the region in Room, so it is not announced here again. */
export function Notices({ notices, canUndo, act }: {
  notices: Notice[], canUndo: boolean, act: (action: RoomAction) => void
}) {
  if (!notices.length) return null
  return <div className="notices">{notices.map(({ id, tone, text, actions = [] }) =>
    <div className={'row ' + tone} key={id}>
      <span className="name"><span aria-hidden="true">{icons[tone]}</span>{text}</span>
      {canUndo && actions.includes('undo') && <button type="button" onClick={() => act({ type: 'undo' })}>Desfazer</button>}
      {actions.includes('retry') &&
        <button type="button" onClick={() => act({ type: 'retryNotice', noticeId: id })}>Tentar de novo</button>}
      {actions.includes('dismiss') &&
        <button type="button" onClick={() => act({ type: 'dismissNotice', noticeId: id })}>Dispensar</button>}
    </div>)}</div>
}
