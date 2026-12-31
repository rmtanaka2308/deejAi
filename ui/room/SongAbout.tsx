import { ExternalLink, Search, X } from 'lucide-react'
import { useEffect, useId, useRef, useState, type FormEvent, type KeyboardEvent } from 'react'
import { fetchSongInfo, type SongInfoResult } from './songInfo'

export type SongAboutTarget = {
  name: string
  artist?: string
  bpm?: number
}

type Props = {
  song?: SongAboutTarget
  onClose: () => void
  /** Optional custom fetch implementation for tests. */
  fetchImpl?: typeof fetch
  /** Optional custom retry delays for tests. */
  retryWaits?: number[]
}

function formatReleaseYear(releaseDate?: string): string | undefined {
  if (!releaseDate) return undefined
  const match = /^(\d{4})/.exec(releaseDate.trim())
  return match ? match[1] : releaseDate.trim()
}

export function SongAbout({ song, onClose, fetchImpl, retryWaits }: Props) {
  const [name, setName] = useState(() => song?.name ?? '')
  const [artist, setArtist] = useState(() => song?.artist ?? '')
  const [loading, setLoading] = useState(false)
  const [result, setResult] = useState<SongInfoResult | null>(null)
  const [validationError, setValidationError] = useState<string | null>(null)

  const nameInputRef = useRef<HTMLInputElement>(null)
  const controllerRef = useRef<AbortController | null>(null)
  const onCloseRef = useRef(onClose)
  onCloseRef.current = onClose

  const titleId = useId()
  const noteId = useId()
  const nameId = useId()
  const artistId = useId()

  useEffect(() => {
    const previousFocus = typeof document !== 'undefined' ? (document.activeElement as HTMLElement | null) : null
    nameInputRef.current?.focus?.()
    return () => {
      controllerRef.current?.abort()
      controllerRef.current = null
      if (previousFocus && typeof previousFocus.focus === 'function') {
        previousFocus.focus()
      }
    }
  }, [])

  useEffect(() => {
    if (typeof addEventListener !== 'function') return
    function onKeyDown(event: globalThis.KeyboardEvent) {
      if (event.key !== 'Escape') return
      event.preventDefault()
      event.stopPropagation()
      onCloseRef.current()
    }
    addEventListener('keydown', onKeyDown)
    return () => removeEventListener('keydown', onKeyDown)
  }, [])

  async function runSearch(searchName: string, searchArtist: string) {
    const trimmedName = searchName.trim()
    const trimmedArtist = searchArtist.trim()
    if (!trimmedName) {
      setValidationError('Digite o nome da música para pesquisar.')
      setResult(null)
      nameInputRef.current?.focus?.()
      return
    }

    setValidationError(null)
    controllerRef.current?.abort()
    const controller = new AbortController()
    controllerRef.current = controller
    setLoading(true)
    setResult(null)

    const matchesCurrentSong = Boolean(
      song
      && trimmedName.toLowerCase() === song.name.trim().toLowerCase()
      && trimmedArtist.toLowerCase() === (song.artist ?? '').trim().toLowerCase(),
    )
    const bpm = matchesCurrentSong ? song?.bpm : undefined

    try {
      const next = await fetchSongInfo(
        { name: trimmedName, artist: trimmedArtist || undefined, bpm },
        { signal: controller.signal, fetchImpl, retryWaits },
      )
      if (!controller.signal.aborted) {
        setResult(next)
        setLoading(false)
      }
    } catch {
      if (!controller.signal.aborted) {
        setLoading(false)
      }
    }
  }

  function handleSubmit(event: FormEvent) {
    event.preventDefault()
    void runSearch(name, artist)
  }

  function handleDialogKeyDown(event: KeyboardEvent<HTMLElement>) {
    if (event.key === 'Escape') {
      event.preventDefault()
      event.stopPropagation()
      onClose()
      return
    }
    // Keep Space from reaching the Room window listener behind the dialog.
    if (event.key === ' ') {
      event.stopPropagation()
    }
  }

  const info = result?.status === 'found' ? result.info : undefined
  const releaseYear = formatReleaseYear(info?.releaseDate)

  return <div className="song-about-backdrop">
    <div className="song-about-scrim" aria-hidden="true" onClick={onClose} />
    <section
      className="song-about-dialog"
      role="dialog"
      aria-modal="true"
      aria-labelledby={titleId}
      aria-describedby={noteId}
      onKeyDown={handleDialogKeyDown}>
      <div className="song-about-header">
        <h2 id={titleId} className="title">Sobre a música</h2>
        <button type="button" className="icon" aria-label="Fechar" title="Fechar" onClick={onClose}>
          <X size={16} aria-hidden="true" />
        </button>
      </div>

      <p id={noteId} className="song-about-note">
        Opcional: ao pesquisar, enviamos nome e autor ao MusicBrainz (dados públicos).
      </p>

      <form className="song-about-form" onSubmit={handleSubmit}>
        <div className="song-about-fields">
          <div className="song-about-field">
            <label htmlFor={nameId}>Nome da música</label>
            <input
              ref={nameInputRef}
              id={nameId}
              name="songName"
              type="text"
              value={name}
              placeholder="Ex.: Garota de Ipanema"
              onChange={event => {
                setName(event.target.value)
                if (validationError) setValidationError(null)
              }}
            />
          </div>
          <div className="song-about-field">
            <label htmlFor={artistId}>Autor (opcional)</label>
            <input
              id={artistId}
              name="songArtist"
              type="text"
              value={artist}
              placeholder="Ex.: Tom Jobim"
              onChange={event => setArtist(event.target.value)}
            />
          </div>
        </div>
        <div className="song-about-actions">
          <button type="submit" className="primary song-about-submit" aria-busy={loading || undefined}>
            <Search size={16} aria-hidden="true" />
            <span>{loading ? 'Pesquisando…' : 'Pesquisar'}</span>
          </button>
          <button type="button" onClick={onClose}>Fechar</button>
        </div>
      </form>

      <div className="song-about-body">
        {validationError && <p className="song-about-message">{validationError}</p>}

        {loading && <p className="song-about-message">Pesquisando no MusicBrainz…</p>}

        {!loading && result?.status === 'none' && (
          <p className="song-about-message">
            Nenhuma gravação encontrada no MusicBrainz para essa busca. Tente ajustar o nome ou deixar o autor em branco.
          </p>
        )}

        {!loading && result?.status === 'error' && (
          <div className="song-about-error">
            <p className="error">{result.message}</p>
            <button type="button" onClick={() => void runSearch(name, artist)}>Tentar de novo</button>
          </div>
        )}

        {!loading && info && (
          <div className="song-about-result">
            <div className="song-about-heading">
              <h3 className="song-about-song-title name">{info.title}</h3>
              {info.artist && <p className="soft name">{info.artist}</p>}
            </div>

            <div className="song-about-vibe">
              <span className="song-about-label">Vibe</span>
              <p>{info.vibe}</p>
            </div>

            {info.genres.length > 0 && (
              <div className="song-about-section">
                <span className="song-about-label">Gêneros e estilos</span>
                <ul className="song-about-chips" aria-label="Gêneros e estilos">
                  {info.genres.map(genre => (
                    <li key={genre} className="song-about-chip genre">{genre}</li>
                  ))}
                </ul>
              </div>
            )}

            {info.tags.length > 0 && (
              <div className="song-about-section">
                <span className="song-about-label">Tags</span>
                <ul className="song-about-chips" aria-label="Tags">
                  {info.tags.map(tag => (
                    <li key={tag} className="song-about-chip">{tag}</li>
                  ))}
                </ul>
              </div>
            )}

            {(info.releases.length > 0 || releaseYear) && (
              <div className="song-about-meta">
                {info.releases.length > 0 && (
                  <p className="soft name">
                    <strong>{info.releases.length === 1 ? 'Álbum:' : 'Álbuns:'}</strong> {info.releases.join(' · ')}
                  </p>
                )}
                {releaseYear && (
                  <p className="soft">
                    <strong>Ano:</strong> {releaseYear}
                  </p>
                )}
              </div>
            )}

            {info.mbid && (
              <a
                className="song-about-link"
                href={info.sourceUrl}
                target="_blank"
                rel="noopener noreferrer">
                <span>Ver gravação no MusicBrainz</span>
                <ExternalLink size={14} aria-hidden="true" />
              </a>
            )}
          </div>
        )}
      </div>
    </section>
  </div>
}
