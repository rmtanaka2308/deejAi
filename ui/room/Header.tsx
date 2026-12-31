import { AlignLeft, FileMusic, FolderOpen, Headphones, Info, Redo2, Save, Settings, Undo2 } from 'lucide-react'
import { use, useEffect, useRef, useState } from 'react'
import { SettingsButton } from '../chat/setup'
import { IconButton } from './IconButton'
import type { RoomAction, RoomState } from './state'

const create = ['newProject', 'Novo projeto'] as const
const saveAs = ['saveProjectAs', 'Salvar como…'] as const

export function Header({
  project, blocked, lyricsOpen, onToggleLyrics, songAboutOpen, onToggleSongAbout,
  audioOutputsOpen, onToggleAudioOutputs, cueActive, cuePlaying, act,
}: Pick<RoomState, 'project' | 'blocked'> & {
  lyricsOpen?: boolean
  onToggleLyrics?: () => void
  songAboutOpen?: boolean
  onToggleSongAbout?: () => void
  audioOutputsOpen?: boolean
  onToggleAudioOutputs?: () => void
  cueActive?: boolean
  cuePlaying?: boolean
  act: (action: RoomAction) => void
}) {
  const [open, setOpen] = useState(false)
  const settings = use(SettingsButton)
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
    {project && <><div className="icons">
      <div className="menu" ref={menu} onKeyDown={event => { if (open && event.key === 'Escape') close() }}
        onBlur={event => { if (event.relatedTarget && !event.currentTarget.contains(event.relatedTarget)) setOpen(false) }}>
        <IconButton icon={FileMusic} name="Projeto" ref={opener} aria-expanded={open} onClick={() => setOpen(!open)} />
        <div hidden={!open}>{[create, saveAs].map(([type, label]) =>
          <button type="button" key={type} onClick={() => { close(); act({ type }) }}>{label}</button>)}</div>
      </div>
      <IconButton icon={FolderOpen} name="Abrir projeto" onClick={() => act({ type: 'openProject' })} />
      <IconButton icon={Save} name={project.unsaved ? 'Salvar · Alterações sem salvar' : 'Salvar'} onClick={() => act({ type: 'saveProject' })}>
        {project.unsaved && <i className="dot" />}</IconButton>
    </div>
    <span className="soft name">{`${project.name ?? 'Projeto novo'}${project.saving ? ' · Salvando…' : ''}`}</span></>}
    <div className="icons push">
      {onToggleLyrics && <IconButton icon={AlignLeft} name="Letras" aria-pressed={!!lyricsOpen} onClick={onToggleLyrics} />}
      {onToggleSongAbout && <IconButton icon={Info} name="Sobre a música" aria-haspopup="dialog" aria-expanded={!!songAboutOpen} onClick={onToggleSongAbout} />}
      {onToggleAudioOutputs && <IconButton
        icon={Headphones}
        name={cuePlaying ? 'Saídas de áudio · Pré-escuta tocando' : cueActive ? 'Saídas de áudio · Fone ativo' : 'Saídas de áudio'}
        className={cuePlaying ? 'icon cue-playing' : cueActive ? 'icon cue-active' : 'icon'}
        aria-haspopup="dialog"
        aria-expanded={!!audioOutputsOpen}
        onClick={onToggleAudioOutputs}>
        {(cueActive || cuePlaying) && <i className="dot cue-dot" />}
      </IconButton>}
      <IconButton icon={Undo2} name="Desfazer" blocked={blocked.undo} onClick={() => act({ type: 'undo' })} />
      <IconButton icon={Redo2} name="Refazer" blocked={blocked.redo} onClick={() => act({ type: 'redo' })} />
      {settings && <IconButton icon={Settings} name="Configurações" data-settings aria-haspopup="dialog" aria-expanded={settings.isOpen} onClick={settings.open} />}
    </div>
  </header>
}
