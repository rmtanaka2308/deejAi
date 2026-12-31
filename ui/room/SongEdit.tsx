import { useEffect, useId, useRef, useState, type FormEvent, type KeyboardEvent, type MouseEvent } from 'react'
import type { RoomAction, Song } from './state'

type Props = {
  song: Song
  act: (action: RoomAction) => void
  onClose: () => void
}

const focusableSelector = 'input:not([disabled]), button:not([disabled]), [tabindex]:not([tabindex="-1"])'

/**
 * Dialog to edit the display title and artist of the currently playing song inside deejAi.
 * Mount with a key per opening/song so the fields start fresh with the latest song values.
 */
export function SongEdit({ song, act, onClose }: Props) {
  const initialTitle = song.name
  const initialArtist = song.artist ?? ''
  const [title, setTitle] = useState(initialTitle)
  const [artist, setArtist] = useState(initialArtist)
  const submitted = useRef(false)
  const dialogRef = useRef<HTMLDivElement>(null)
  const titleInputRef = useRef<HTMLInputElement>(null)
  const titleId = useId()
  const titleInputId = useId()
  const titleHintId = useId()
  const artistInputId = useId()
  const noteId = useId()

  useEffect(() => {
    titleInputRef.current?.focus()
  }, [])

  useEffect(() => {
    if (typeof window === 'undefined' || typeof window.addEventListener !== 'function') return
    function onWindowKeyDown(event: globalThis.KeyboardEvent) {
      if (event.key !== 'Escape' || event.defaultPrevented) return
      event.preventDefault()
      onClose()
    }
    window.addEventListener('keydown', onWindowKeyDown)
    return () => window.removeEventListener('keydown', onWindowKeyDown)
  }, [onClose])

  const nextTitle = title.trim()
  const nextArtist = artist.trim()
  const canSave = !!song.id.trim() && (nextTitle !== initialTitle || nextArtist !== initialArtist)

  function handleSubmit(event: FormEvent<HTMLFormElement>) {
    event.preventDefault()
    if (!canSave || submitted.current) return
    submitted.current = true
    act({ type: 'editSongInfo', songId: song.id, title: nextTitle, artist: nextArtist })
    onClose()
  }

  function handleKeyDown(event: KeyboardEvent<HTMLDivElement>) {
    if (event.key === 'Escape') {
      event.preventDefault()
      event.stopPropagation()
      onClose()
      return
    }
    if (event.key === 'Enter' && event.repeat) event.preventDefault()
    if (event.key === 'Tab') {
      const container = dialogRef.current
      if (container && typeof container.querySelectorAll === 'function') {
        const focusable = Array.from(container.querySelectorAll<HTMLElement>(focusableSelector))
        if (focusable.length > 0) {
          const first = focusable[0]
          const last = focusable[focusable.length - 1]
          const active = typeof document !== 'undefined' ? document.activeElement : null
          if (event.shiftKey) {
            if (active === first || !container.contains?.(active as Node | null)) {
              event.preventDefault()
              last.focus()
            }
          } else if (active === last || !container.contains?.(active as Node | null)) {
            event.preventDefault()
            first.focus()
          }
        }
      }
    }
    // Keep Space, Enter and editing shortcuts inside the dialog so Room shortcuts do not fire behind it.
    event.stopPropagation()
  }

  function handleBackdropMouseDown(event: MouseEvent<HTMLDivElement>) {
    if (event.target !== event.currentTarget) return
    event.preventDefault()
    onClose()
  }

  return <div className="song-edit-backdrop" onMouseDown={handleBackdropMouseDown}>
    <div
      ref={dialogRef}
      className="panel song-edit"
      role="dialog"
      aria-modal="true"
      aria-labelledby={titleId}
      aria-describedby={noteId}
      onKeyDown={handleKeyDown}
    >
      <h3 id={titleId} className="title">Editar nome e autor</h3>
      <form className="stack" onSubmit={handleSubmit}>
        <div className="song-edit-field">
          <label htmlFor={titleInputId}>Nome da música</label>
          <input
            ref={titleInputRef}
            id={titleInputId}
            type="text"
            value={title}
            aria-describedby={titleHintId}
            onChange={event => setTitle(event.target.value)}
          />
          <small id={titleHintId}>Vazio usa o nome do arquivo</small>
        </div>
        <div className="song-edit-field">
          <label htmlFor={artistInputId}>Autor</label>
          <input
            id={artistInputId}
            type="text"
            value={artist}
            onChange={event => setArtist(event.target.value)}
          />
        </div>
        <p id={noteId} className="soft song-edit-note">Muda só no deejAi; não altera o arquivo de áudio.</p>
        <div className="row song-edit-actions">
          <button type="button" onClick={onClose}>Cancelar</button>
          <button type="submit" className="primary" disabled={!canSave}>Salvar</button>
        </div>
      </form>
    </div>
  </div>
}
