import { useEffect, useRef, useState } from 'react'
import { Action } from './Action'
import type { RoomAction, RoomState } from './state'

const opening = [['newProject', 'Novo projeto'], ['openProject', 'Abrir…']] as const
const saving = [['saveProject', 'Salvar'], ['saveProjectAs', 'Salvar como…']] as const

export function Header({ project, blocked, act }: Pick<RoomState, 'project' | 'blocked'> & {
  act: (action: RoomAction) => void
}) {
  const [open, setOpen] = useState(false)
  const opener = useRef<HTMLButtonElement>(null)
  const menu = useRef<HTMLDivElement>(null)
  // A click on an empty place gives the focus to nothing, so onBlur alone would leave the menu open.
  useEffect(() => {
    if (!open) return
    const press = (event: PointerEvent) => { if (!menu.current?.contains(event.target as Node)) setOpen(false) }
    addEventListener('pointerdown', press)
    return () => removeEventListener('pointerdown', press)
  }, [open])
  function close() {
    setOpen(false)
    opener.current?.focus()
  }
  return <header className="room-header">
    <div className="brand"><svg viewBox="0 0 24 24" aria-hidden="true">
      <path stroke="currentColor" strokeWidth="2.6" d="M2 10v4M6 6v12M10 2v20M14 8v8M18 5v14M22 10v4" /></svg>
      <span>deej<b>Ai</b></span></div>
    <h1 className="title">Sala</h1>
    {project && <><div className="menu" ref={menu} onKeyDown={event => { if (open && event.key === 'Escape') close() }}
      onBlur={event => { if (event.relatedTarget && !event.currentTarget.contains(event.relatedTarget)) setOpen(false) }}>
      <button type="button" ref={opener} aria-expanded={open} onClick={() => setOpen(!open)}>Projeto</button>
      <div hidden={!open}>{[...project.opens ? opening : [], ...saving].map(([type, label]) =>
        <button type="button" key={type} onClick={() => { close(); act({ type }) }}>{label}</button>)}</div>
    </div>
    <span className="soft name">{project.name ?? 'Projeto novo'}{project.saving ? ' · Salvando…'
      : project.unsaved && ' · Alterações sem salvar'}</span></>}
    <div className="row push">
      <Action blocked={blocked.undo} onClick={() => act({ type: 'undo' })}>Desfazer</Action>
      <Action blocked={blocked.redo} onClick={() => act({ type: 'redo' })}>Refazer</Action>
    </div>
  </header>
}
