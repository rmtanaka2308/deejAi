import { Ban, createLucideIcon, FolderPlus, Headphones, Layers, Play, Trash2 } from 'lucide-react'
import { Fragment, memo, useId } from 'react'
import { Action } from './Action'
import type { AudioOutputsState, CueSliceRequest } from './audioCue'
import { AutoMode } from './AutoMode'
import { BridgeLink, type BridgeEntry } from './BridgeLink'
import { ChangeButton } from './ChangeButton'
import { Editor } from './Editor'
import { IconButton } from './IconButton'
import { MashupButton, MashupProgress } from './Mashup'
import { Notices } from './Notices'
import { Card, Played } from './Played'
import { Ring } from './Ring'
import { bridgeBlock, nextSongOf, visibleQueue } from './rules'
import { clock, longTransition, shortTransition, suggestionsOff, suggestionsOffWithOrder, transitions } from './texts'
import type { QueuedSong, RoomAction, RoomState } from './state'
import { Suggestion } from './Suggestion'
import { useKeptFocus } from './useKeptFocus'
import { useMove } from './useMove'
import { useRequeue } from './useRequeue'
import type { SongPress } from './useSongChange'
import type { SpectrumReader } from './waveform'

type Act = { act: (action: RoomAction) => void }

/** The library has no note with a plus, so this one follows its lines. */
const MusicPlus = createLucideIcon('music-plus', [
  ['circle', { cx: '6.5', cy: '17.5', r: '3', key: 'head' }], ['path', { d: 'M9.5 17.5V4l6 2.6M18 11v7M14.5 14.5h7', key: 'rest' }],
])

/** Written, because adding songs is the only thing left to do in the empty screen. */
export function AddSongs({ act }: Act) {
  return <>
    <button type="button" className="primary" onClick={() => act({ type: 'addSongs' })}>
      <span aria-hidden="true">+ </span>Adicionar músicas…</button>
    <button type="button" onClick={() => act({ type: 'addFolder' })}>Adicionar pasta…</button>
  </>
}

type Cells = Act & {
  song: QueuedSong, place: number
  /** The bridge mashup that leads into this song, when there is one. */
  incomingBridge?: BridgeEntry
  /** Whether this song is part of an active mashup block. */
  inMashup?: boolean
  /** How to move it with the keys, only while it is being moved. */
  moving?: string
  /** Its transition is open in the editor. */
  editing: boolean
  /** The change to this song is about to start. */
  coming?: boolean
  /** Separate headphone output is active, so rows offer a quick cue button. */
  cueDeviceActive?: boolean
  /** Song id currently playing in the headphone cue, if any. */
  cuePlayingSongId?: string
  onPlayCue?: (request: CueSliceRequest) => Promise<AudioOutputsState | null>
  onStopCue?: () => Promise<AudioOutputsState | null>
  change: (press: SongPress) => void
}

function Cells({
  song, place, incomingBridge, inMashup, moving, editing, coming,
  cueDeviceActive, cuePlayingSongId, onPlayCue, onStopCue, help, change, act,
}: Cells & { help?: string }) {
  const { id, name, artist, transition, transitionBlocked, blocked } = song
  const bridgeBlocked = incomingBridge ? incomingBridge.blocked : blocked
  const removeBlocked = blocked ?? (inMashup ? 'Esta música faz parte de um mashup. Tire o mashup no × primeiro.' : undefined)
  const cuePlayingHere = Boolean(cueDeviceActive && cuePlayingSongId === id)
  return <>
    <ChangeButton icon={Play} name={`Tocar ${name} agora`} tip="Tocar agora" className="play" blocked={song.playBlocked}
      songId={id} coming={coming} change={change} data-play="" />
    <span className="number">{String(place).padStart(2, '0')}</span>
    <div className="grow name"><strong>{name}</strong>{artist && ' · ' + artist}
      {/* Under the name, so the buttons do not move away from the pointer. */}
      {(blocked || moving) && <small className="below" id={help}>{blocked ?? moving}</small>}
    </div>
    {!song.ready ? <Ring reading={song.reading} />
      : incomingBridge ? <Action className="bridge-change" blocked={bridgeBlocked} reasonId={blocked ? help : undefined}
        quiet={!!incomingBridge.blocked && !blocked} data-tip={incomingBridge.blocked}
        aria-label={`Transição · mashup${incomingBridge.ready ? '' : ', preparando'}, para ${name}`} aria-expanded={editing}
        onClick={() => act(editing ? { type: 'cancelTransition' } : { type: 'editTransition', songId: id })}>
        <Layers aria-hidden="true" />Transição · mashup{incomingBridge.ready ? '' : ' · preparando'}</Action>
      : !transition ? <small>{transitionBlocked ?? 'Preparando transição…'}</small>
      : <Action blocked={blocked} reasonId={help} aria-label={`Transição · ${shortTransition(transition)}, para ${name}`}
        aria-expanded={editing} onClick={() => act(editing ? { type: 'cancelTransition' } : { type: 'editTransition', songId: id })}>
        Transição · {shortTransition(transition)}</Action>}
    {song.seconds !== undefined && <span className="number accent">{clock(song.seconds)}</span>}
    {cueDeviceActive && song.ready && !song.bridge && onPlayCue && onStopCue && (
      <IconButton
        icon={Headphones}
        name={cuePlayingHere ? `Parar pré-escuta de ${name}` : `Pré-escutar ${name} no fone`}
        tip={cuePlayingHere ? 'Parar pré-escuta' : 'Ouvir no fone'}
        className={cuePlayingHere ? 'icon cue-row playing' : 'icon cue-row'}
        aria-pressed={cuePlayingHere}
        onClick={() => void (cuePlayingHere ? onStopCue() : onPlayCue({ songId: id, kind: 'song' }))}
      />
    )}
    <IconButton icon={Trash2} name={'Remover ' + name} tip="Remover" className="icon remove" blocked={removeBlocked}
      reasonId={blocked ? help : undefined} data-remove=""
      onClick={() => act({ type: 'removeSong', songId: id })} />
  </>
}

/** Drawn again only when its own song or place changes, so what happens to one song does not draw 100. */
const Row = memo(function Row({ space, hint, handlers, ...cells }: Cells & {
  /** The song is in the hand, and this is the empty space where it would enter. */
  space: boolean
  /** The id of what says how to start moving it. */
  hint: string
  handlers: ReturnType<typeof useMove>['handlers']
}) {
  const help = useId()
  const { song: { id, name, blocked }, inMashup, moving } = cells
  const look = (blocked ? '' : ' loose') + (inMashup ? ' in-mashup' : '') + (space ? ' space' : moving ? ' moving' : '')
  return <li className={'row line queue-song' + look} data-song={id} aria-label={name} aria-describedby={blocked || moving ? help : hint}
    {...handlers(cells.song)}><Cells {...cells} help={help} /></li>
})

/** Where a song that played would go back to the queue. */
const Space = ({ index, end, height }: NonNullable<ReturnType<typeof useRequeue>['space']>) =>
  <li className="row line space open" data-song="space" data-end={end || undefined} aria-hidden="true" style={{ height }}>
    <small>{end ? 'Fim da fila' : `Posição ${index + 1}`}</small></li>

/** Drawn again only when the queue changes, not on every tick of the playback. */
export const Queue = memo(function Queue({
  queue, played, current, notices, automaticOrder, shuffle, suggestionsOn, suggestion, editor, canUndo, busy, counting, coming,
  cueDeviceActive, cuePlayingSongId, onPlayCue, onStopCue, readSpectrum, change, act, say,
}: Act & Pick<RoomState, 'queue' | 'played' | 'notices' | 'automaticOrder' | 'shuffle' | 'suggestionsOn' | 'suggestion' | 'editor'> & {
  canUndo: boolean
  /** Why another mashup cannot start now. */
  busy?: string
  /** The id of the song right before the queue. */
  current?: string
  /** The player panel does not show how many songs are ready, so the queue does. */
  counting: boolean
  /** The change to the first song is about to start. */
  coming: boolean
  cueDeviceActive?: boolean
  cuePlayingSongId?: string
  onPlayCue?: (request: CueSliceRequest) => Promise<AudioOutputsState | null>
  onStopCue?: () => Promise<AudioOutputsState | null>
  readSpectrum?: SpectrumReader
  change: (press: SongPress) => void
  say: (text: string) => void
}) {
  const { list, moving, held, float, keys, songs, answer, handlers } = useMove(queue, act, say, suggestion)
  const hint = useId()
  const visible = visibleQueue(queue)
  const visibleShown = visibleQueue(songs)
  const ready = visible.filter(s => s.ready).length
  const nextSongId = nextSongOf(queue)?.id
  const edited = editor && queue.find(s => s.id === editor.songId)
  const help = 'Use ↑ e ↓. Enter confirma' + (keys ? ', Tab aceita a sugestão e Esc a dispensa.' : ' e Esc cancela.')
  const keptFocus = useKeptFocus(queue)
  // After the focus was kept, because the new row takes it.
  const back = useRequeue(list, { queue: songs, known: queue, played, notices, current, act, say })
  const { space: gap, held: card } = back

  return <section className="queue" aria-label="Fila" {...keptFocus}>
    <div className="row">
      <h2 className="title" tabIndex={-1}>Fila · {visible.length}</h2>
      <span className="soft">{[shuffle ? 'Aleatório' : automaticOrder && 'Ordem automática',
        counting && ready < visible.length && `${ready} de ${visible.length} prontas`].filter(Boolean).join(' · ')}</span>
      <AutoMode shuffle={shuffle} />
      <div className="row push">
        {suggestionsOn !== undefined && <button type="button" className="quiet-toggle"
          onClick={() => act({ type: 'setSuggestions', on: !suggestionsOn })}>
          {suggestionsOn ? 'Desligar' : 'Ativar'} sugestões</button>}
        <div className="icons">
          <MashupButton busy={busy} act={act} />
          <IconButton icon={MusicPlus} name="Adicionar músicas" onClick={() => act({ type: 'addSongs' })} />
          <IconButton icon={FolderPlus} name="Adicionar pasta" onClick={() => act({ type: 'addFolder' })} />
        </div>
      </div>
    </div>
    <Notices notices={notices} canUndo={canUndo} act={act} />
    <MashupProgress act={act} />
    {suggestionsOn === false && <p>{automaticOrder && !shuffle ? suggestionsOffWithOrder : suggestionsOff}</p>}
    {suggestion && <Suggestion id={suggestion.id} keys={keys} act={answer}>
      <small>{' · '}Sugestão para a próxima</small>
      <h3 className="title">{[suggestion.song.name, suggestion.song.artist].filter(Boolean).join(' · ')}</h3>
      {suggestion.reason} {longTransition(suggestion.transition)}. {transitions[suggestion.transition.type].help}
    </Suggestion>}
    {editor && edited && <Editor key={editor.id ?? editor.songId} editor={editor} song={edited} automaticOrder={automaticOrder} readSpectrum={readSpectrum} act={act} say={say} />}
    {!visible.length && <p className="soft">A fila está vazia. Adicione músicas para a mixagem continuar.</p>}
    <div className="songs" ref={list} onContextMenu={event => {
      // Holding a finger takes the song.
      if ((event.nativeEvent as PointerEvent).pointerType === 'touch') event.preventDefault()
    }}>
      <ol>{(() => {
        let shown = 0
        const heldIds = held ? new Set(bridgeBlock(songs, held.song.id).songs.map(s => s.id)) : undefined
        return songs.map((song, index) => {
          if (song.bridge) {
            // A bridge right after the playing song is shown in "A seguir" (Player.tsx).
            if (index === 0) return null
            return <li key={song.id} className={'bridge-link' + (heldIds?.has(song.id) ? ' space' : '')}>
              <BridgeLink bridge={song as BridgeEntry} act={act} />
            </li>
          }
          const visual = shown++
          const incomingBridge = songs[index - 1]?.bridge ? songs[index - 1] as BridgeEntry : undefined
          const outgoingBridge = songs[index + 1]?.bridge ? songs[index + 1] as BridgeEntry : undefined
          const inMashup = !!incomingBridge || !!outgoingBridge
          const space = !!heldIds?.has(song.id) || !!card && song.replacesId === card.song.id
          return <Fragment key={song.id}>{gap?.index === visual && <Space {...gap} />}<Row song={song}
            incomingBridge={incomingBridge} inMashup={inMashup}
            place={visual + (gap && gap.index <= visual ? 2 : 1)} moving={moving?.songId === song.id && !space ? help : undefined}
            space={space} hint={hint} editing={editor?.songId === song.id}
            coming={coming && song.id === nextSongId}
            cueDeviceActive={cueDeviceActive} cuePlayingSongId={cuePlayingSongId}
            onPlayCue={onPlayCue} onStopCue={onStopCue}
            handlers={handlers} change={change} act={act} /></Fragment>
        })
      })()}{gap?.index === visibleShown.length && <Space {...gap} />}</ol>
      {!!played?.length && <Played songs={played} ending={!!gap?.end} press={back.press} requeue={back.requeue} />}
    </div>
    <p id={hint} hidden>Enter para mover.</p>
    {/* Covers the page, so nothing under the song answers to the mouse and the cursor is the same everywhere. */}
    {held && <div className={'hand' + (held.landing ? ' landing' : held.refused ? ' refused' : '')} aria-hidden="true"
      onWheel={event => { list.current!.scrollTop += event.deltaY }}>
      <div key={held.key} ref={float} inert className="row line queue-song" style={{ width: held.width, height: held.height }}>
        <Cells song={songs.find(s => s.id === held.song.id) ?? held.song} change={change} act={act} editing={editor?.songId === held.song.id}
          place={(visibleShown.findIndex(s => s.id === held.song.id) + 1) || 1} />
      </div>
    </div>}
    {card && <div className={'hand' + (card.landing ? ' landing' : card.refused ? ' refused' : '')} aria-hidden="true"
      onWheel={event => { list.current!.scrollTop += event.deltaY }}>
      <div key={card.key} ref={back.float} inert className="row line" style={{ width: card.width, minHeight: card.height }}>
        {card.refused && <Ban className="warning" />}
        <Card song={card.song}>{card.refused && <small className="below warning">{card.refused}</small>}</Card>
      </div>
    </div>}
  </section>
})
