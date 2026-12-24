import { memo, useId } from 'react'
import { Action } from './Action'
import { Editor } from './Editor'
import { Notices } from './Notices'
import { Ring } from './Ring'
import { clock, longTransition, shortTransition, suggestionsOff, transitions } from './texts'
import type { QueuedSong, RoomAction, RoomState } from './state'
import { Suggestion } from './Suggestion'
import { useKeptFocus } from './useKeptFocus'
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

/** Drawn again only when its own song or place changes, so what happens to one song does not draw 100. */
const Row = memo(function Row({ song, place, moving, lifted, editing, handlers, act }: Act & {
  song: QueuedSong, place: number
  /** How to move it with the keys, only while it is being moved. */
  moving?: string
  /** It is under the pointer. */
  lifted: boolean
  /** Its transition is open in the editor. */
  editing: boolean
  handlers: ReturnType<typeof useMove>['handlers']
}) {
  const help = useId()
  const { id, name, artist, transition, blocked } = song
  const move = blocked ? undefined : handlers(song)
  const look = lifted ? ' moving lifted' : moving ? ' moving' : ''
  return <li className={'row line' + (move ? ' loose' : '') + look} data-song={id} {...move?.row}>
    <span className="number">{String(place).padStart(2, '0')}</span>
    <div className="grow name"><strong>{name}</strong>{artist && ' · ' + artist}
      {song.fixed && <small> · Posição fixa</small>}
      {/* Under the name, so the buttons do not move away from the pointer. */}
      {(blocked || moving) && <small className="below" id={help}>{blocked ?? moving}</small>}
    </div>
    {song.seconds !== undefined && <span className="number accent">{clock(song.seconds)}</span>}
    {!song.ready ? <Ring reading={song.reading} />
      : !transition ? <span className="soft">Transição automática</span>
      : <Action blocked={blocked} reasonId={help} aria-label={`Transição · ${shortTransition(transition)}, para ${name}`}
        aria-expanded={editing} onClick={() => act(editing ? { type: 'cancelTransition' } : { type: 'editTransition', songId: id })}>
        Transição · {shortTransition(transition)}</Action>}
    <Action className="grip" blocked={blocked} reasonId={help} aria-label={'Mover ' + name} aria-pressed={!!moving || lifted}
      aria-describedby={moving ? help : undefined} {...move?.button}><span aria-hidden="true">⠿ </span>Mover</Action>
    <Action blocked={blocked} reasonId={help} aria-label={'Remover ' + name} data-remove=""
      onClick={() => act({ type: 'removeSong', songId: id })}>Remover</Action>
  </li>
})

/** Drawn again only when the queue changes, not on every tick of the playback. */
export const Queue = memo(function Queue({
  queue, notices, automaticOrder, suggestionsOn, suggestion, editor, canUndo, counting, act, say,
}: Act & Pick<RoomState, 'queue' | 'notices' | 'automaticOrder' | 'suggestionsOn' | 'suggestion' | 'editor'> & {
  canUndo: boolean
  /** The player panel does not show how many songs are ready, so the queue does. */
  counting: boolean
  say: (text: string) => void
}) {
  const { list, moving, lifted, keys, songs, answer, handlers } = useMove(queue, act, say, suggestion)
  const ready = queue.filter(s => s.ready).length
  const edited = editor && queue.find(s => s.id === editor.songId)
  const help = 'Use ↑ e ↓. Enter confirma' + (keys ? ', Tab aceita a sugestão e Esc a dispensa.' : ' e Esc cancela.')
  const keptFocus = useKeptFocus(queue)

  return <section className="queue" aria-label="Fila" {...keptFocus}>
    <div className="row">
      <h2 className="title" tabIndex={-1}>Fila · {queue.length}</h2>
      <span className="soft">{[automaticOrder && 'Ordem automática',
        counting && ready < queue.length && `${ready} de ${queue.length} prontas`].filter(Boolean).join(' · ')}</span>
      <div className="row push">
        {suggestionsOn !== undefined && <button type="button"
          onClick={() => act({ type: 'setSuggestions', on: !suggestionsOn })}>
          {suggestionsOn ? 'Desligar' : 'Ativar'} sugestões</button>}
        <AddSongs act={act} />
      </div>
    </div>
    <Notices notices={notices} canUndo={canUndo} act={act} />
    {suggestionsOn === false && <p>{suggestionsOff}</p>}
    {suggestion && <Suggestion id={suggestion.id} keys={keys} act={answer}>
      <small>Sugestão para a próxima</small>
      <h3 className="title">{[suggestion.song.name, suggestion.song.artist].filter(Boolean).join(' · ')}</h3>
      {suggestion.reason} {longTransition(suggestion.transition)}. {transitions[suggestion.transition.type].help}
    </Suggestion>}
    {editor && edited && <Editor key={editor.songId} editor={editor} song={edited} act={act} say={say} />}
    {!queue.length && <p className="soft">A fila está vazia. Adicione músicas para a mixagem continuar.</p>}
    <ol ref={list}>{songs.map((song, index) => {
      const mine = moving?.songId === song.id
      return <Row key={song.id} song={song} place={index + 1} moving={mine && !lifted ? help : undefined}
        lifted={mine && lifted} editing={editor?.songId === song.id} handlers={handlers} act={act} />
    })}</ol>
  </section>
})
