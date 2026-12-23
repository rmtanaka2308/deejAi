import { memo, useId, useLayoutEffect, useRef } from 'react'
import { Action } from './Action'
import { Notices } from './Notices'
import { clock, shortTransition } from './texts'
import type { QueuedSong, RoomAction, RoomState } from './state'
import { useMove } from './useMove'

type Act = { act: (action: RoomAction) => void }

/** `primary` when adding songs is the only thing left to do. */
export function AddSongs({ act, primary }: Act & { primary?: boolean }) {
  return <>
    <button type="button" className={primary ? 'primary' : undefined} onClick={() => act({ type: 'addSongs' })}>
      <span aria-hidden="true">+ </span>Adicionar músicas…</button>
    <button type="button" onClick={() => act({ type: 'addFolder' })}>Adicionar pasta…</button>
  </>
}

function Row({ song, place, moving, handlers, onRemove, act }: Act & {
  song: QueuedSong, place: number, moving: boolean
  handlers: ReturnType<ReturnType<typeof useMove>['handlers']>, onRemove: () => void
}) {
  const help = useId()
  const { id, name, artist, transition, blocked } = song
  return <li className={'row line track' + (moving ? ' moving' : '')} data-song={id}>
    <span className="number">{String(place).padStart(2, '0')}</span>
    <div className="grow name"><strong>{name}</strong>{artist && ' · ' + artist}
      {song.fixed && <small> · Posição fixa</small>}
      {/* Under the name, so the buttons do not move away from the pointer. */}
      {(blocked || moving) && <small className="below" id={help}>{blocked ?? 'Use ↑ e ↓. Enter confirma e Esc cancela.'}</small>}
    </div>
    {song.seconds !== undefined && <span className="number accent">{clock(song.seconds)}</span>}
    {!song.ready ? <span className="wait">Preparando…</span>
      : !transition ? <span className="soft">Transição automática</span>
      : <Action blocked={blocked} reasonId={help} aria-label={`Transição · ${shortTransition(transition)}, para ${name}`}
        onClick={() => act({ type: 'editTransition', songId: id })}>Transição · {shortTransition(transition)}</Action>}
    <Action className="grip" blocked={blocked} reasonId={help} aria-label={'Mover ' + name} aria-pressed={moving}
      aria-describedby={moving ? help : undefined} {...(blocked ? undefined : handlers)}><span aria-hidden="true">⠿ </span>Mover</Action>
    <Action blocked={blocked} reasonId={help} aria-label={'Remover ' + name} data-remove="" onClick={onRemove}>Remover</Action>
  </li>
}

/** Drawn again only when the queue changes, not on every tick of the playback. */
export const Queue = memo(function Queue({ queue, notices, canUndo, counting, act, say }: Act & {
  queue: RoomState['queue'], notices: RoomState['notices'], canUndo: boolean
  /** The player panel does not show how many songs are ready, so the queue does. */
  counting: boolean
  say: (text: string) => void
}) {
  const { list, moving, songs, handlers } = useMove(queue, act, say)
  const heading = useRef<HTMLHeadingElement>(null)
  const removed = useRef<{ id: string, index: number }>(undefined)
  const ready = queue.filter(s => s.ready).length

  // Removing takes the focused button away. Without this, the next Space would pause the music.
  useLayoutEffect(() => {
    if (!removed.current || queue.some(s => s.id === removed.current!.id)) return
    const { index } = removed.current
    removed.current = undefined
    if (document.activeElement !== document.body) return
    const row = list.current?.children[Math.min(index, queue.length - 1)]
    ;(row?.querySelector<HTMLElement>('[data-remove]') ?? heading.current)?.focus()
  }, [queue, list])

  return <section className="queue" aria-label="Fila">
    <div className="row">
      <h2 className="title" ref={heading} tabIndex={-1}>Fila · {queue.length}</h2>
      <span className="soft">Ordem automática{counting && ready < queue.length && ` · ${ready} de ${queue.length} prontas`}</span>
      <div className="row push"><AddSongs act={act} /></div>
    </div>
    <Notices notices={notices} canUndo={canUndo} act={act} />
    {!queue.length && <p className="soft">A fila está vazia. Adicione músicas para a mixagem continuar.</p>}
    <ol ref={list}>{songs.map((song, index) =>
      <Row key={song.id} song={song} place={index + 1} moving={moving?.songId === song.id} handlers={handlers(song)} act={act}
        onRemove={() => {
          removed.current = { id: song.id, index }
          act({ type: 'removeSong', songId: song.id })
        }} />)}</ol>
  </section>
})
