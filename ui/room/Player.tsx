import { Layers, Pause, Pencil, Play, Shuffle, SkipBack, SkipForward } from 'lucide-react'
import { use, useCallback, useEffect, useId, useLayoutEffect, useRef, useState, useSyncExternalStore, type RefObject } from 'react'
import { Action } from './Action'
import { createBars, type Scene } from './bars'
import { BridgeLink, type BridgeEntry } from './BridgeLink'
import { ChangeButton } from './ChangeButton'
import { coverSnapshot, ensureCover, getCover, subscribeCovers } from './covers'
import { IconButton } from './IconButton'
import { MashupNow } from './Mashup'
import { nextSongOf, seekWaits, visibleQueue } from './rules'
import { clock, longTransition, mashupOf, mashupStep, seconds, shortTransition } from './texts'
import type { MashupWork, Playback, RoomAction, RoomState } from './state'
import { songColorPairs } from './songColors'
import { SongEdit } from './SongEdit'
import { Volume } from './Volume'
import { useSeek } from './useSeek'
import type { SongPress } from './useSongChange'

function status({ state, mix }: Playback) {
  if (mix) return (state === 'paused' ? 'Troca em pausa' : 'Trocando') + ' · faltam ' +
    seconds(Math.max(0, Math.ceil(mix.total - mix.elapsed)))
  return { stopped: 'Tudo pronto para tocar', playing: 'Tocando agora', paused: 'Em pausa' }[state]
}

function Preparing({ playback, queue }: Pick<RoomState, 'playback' | 'queue'>) {
  const songs = playback ? 1 : 0
  const visible = visibleQueue(queue)
  return <>
    <h2 className="title">Preparando {visible.filter(s => s.ready).length + songs} de {visible.length + songs} músicas…</h2>
    {/* The approved text was about the beat, but a song is ready when its file is read, and its beat is found later. */}
    <p className="spoken">Estamos lendo os arquivos.{playback && ` ${playback.song.name} já pode tocar.`}</p>
  </>
}

/** What is playing. The screen shows little, and what it only hints at is written for who hears it. */
function Now({ playback, color, coverUrl, editing, editButtonRef, onEdit }: {
  playback: Playback
  color: (song: { id: string }) => string
  coverUrl?: string
  editing: boolean
  editButtonRef: RefObject<HTMLButtonElement | null>
  onEdit: () => void
}) {
  const { song, mix, bridge } = playback
  if (bridge && !mix) {
    const stateWord = { playing: 'tocando', paused: 'em pausa', stopped: 'pronto' }[playback.state]
    return <>
      <p className="spoken">{status(playback)}</p>
      <span className="bridge-now"><Layers aria-hidden="true" />Mashup · {stateWord}</span>
      <h2 className="display name">{bridge.voice} · {bridge.base}</h2>
      <span className="soft name">Voz de {bridge.voice} sobre a base de {bridge.base}</span>
    </>
  }
  const canEdit = !bridge
  const editBlocked = !song.id.trim() ? 'Não é possível editar esta música agora.' : undefined
  const artists = [song.artist, mix?.to.artist].filter(Boolean).join(' → ')
  const speed = !mix && song.bpm ? Math.round(song.bpm) + ' BPM' : ''
  const title = <>
    <div className="now-title-row">
      <h2 className="display name">{mix ? <><span style={{ color: color(song) }}>{song.name}</span> <small>→</small>{' '}
        <span style={{ color: color(mix.to) }}>{mix.to.name}</span></> : song.name}</h2>
      {canEdit && <IconButton
        ref={editButtonRef}
        icon={Pencil}
        name="Editar nome e autor"
        className="icon song-edit-trigger"
        blocked={editBlocked}
        aria-haspopup="dialog"
        aria-expanded={editing}
        onClick={onEdit}
      />}
    </div>
    <span className="soft name">{[artists, speed].filter(Boolean).join(' · ')}</span>
  </>
  return <>
    <p className="spoken">{status(playback)}</p>
    {bridge && mix && <span className="bridge-now"><Layers aria-hidden="true" />
      Mashup · {playback.state === 'paused' ? 'em pausa' : 'trocando'}</span>}
    {coverUrl ? <div className="now-with-cover">
      <img className="song-cover" src={coverUrl} alt="" aria-hidden="true" />
      <div className="now-text">{title}</div>
    </div> : title}
    {mix && <p className="spoken">{longTransition(mix.transition)}</p>}
  </>
}

/** The job can belong to any pair. Only confirmed bridges belong under "A seguir". */
function PlayerMashupWork({ act }: { act: (action: RoomAction) => void }) {
  const work = use(MashupNow)
  return work && <PlayerWork work={work} act={act} />
}

function PlayerWork({ work, act }: { work: MashupWork, act: (action: RoomAction) => void }) {
  const task = useRef<HTMLDivElement>(null)
  useLayoutEffect(() => {
    const leaving = task.current!
    // Cancelar leaves with the work. Without a new place for the focus, the next Space would pause the music.
    return () => {
      if (leaving.contains(document.activeElement)) leaving.closest('.room')?.querySelector<HTMLElement>('.mashup')?.focus()
    }
  }, [])
  const percent = Math.round(work.progress * 100)
  const step = mashupStep(work)
  const pair = mashupOf(work.voice, work.base)
  const title = `Mashup · ${step}`
  return <div ref={task} className="mashup-task" role="group" aria-label={`${title}. ${pair} (${percent}%)`}>
    <span className="bridge-now"><Layers aria-hidden="true" />{title}</span>
    <small className="name">{pair}</small>
    <div className="row next-mashup-progress">
      <progress aria-label={`${step} · ${pair}`} value={percent} max={100} />
      <span className="number">{percent}%</span>
      <button type="button" aria-label={`Cancelar mashup: ${pair}`}
        onClick={() => act({ type: 'cancelMashup' })}>Cancelar</button>
    </div>
  </div>
}

/** The sound of the songs behind the words. The drawing asks for the levels by itself, so nothing else changes in the page. */
function Bars(scene: Scene) {
  const canvas = useRef<HTMLCanvasElement>(null), bars = useRef<ReturnType<typeof createBars>>(undefined)
  useEffect(() => {
    const made = bars.current = createBars(canvas.current!)
    return () => made.stop()
  }, [])
  useEffect(() => bars.current!.show(scene))
  return <canvas ref={canvas} aria-hidden="true" />
}

export function Player({ playback, queue, blocked, output, shuffle, editorSongId, levels, coming, change, act }: Pick<RoomState, 'playback' | 'queue' | 'blocked' | 'output' | 'shuffle'> & {
  editorSongId?: string
  levels?: Scene['levels'], act: (action: RoomAction) => void
  /** The change to the next song is about to start. */
  coming: boolean
  change: (press: SongPress) => void
}) {
  useSyncExternalStore(subscribeCovers, coverSnapshot, coverSnapshot)
  const started = playback && (playback.state !== 'stopped' || queue.every(s => s.ready)) ? playback : undefined
  const mix = started?.mix
  const bridge = queue[0]?.bridge ? queue[0] as BridgeEntry : undefined
  const next = nextSongOf(queue)
  const editingNext = !!next && editorSongId === next.id
  const waits = seekWaits({ playback: started, queue }) ? 'Espere a troca terminar para avançar ou voltar.' : undefined
  const { point, end, bar } = useSeek(started, !!waits, act)
  const [help, whyPlay] = [useId(), useId()]
  const activeSongs = [playback?.song, playback?.mix?.to, ...queue].filter(song => !!song)
  useEffect(() => {
    if (playback?.song && !playback.bridge) ensureCover(playback.song)
    if (playback?.mix?.to) ensureCover(playback.mix.to)
    if (next && !next.bridge) ensureCover(next)
  }, [playback?.song?.id, playback?.mix?.to?.id, next?.id, playback?.bridge, next?.bridge])
  const colors = songColorPairs(activeSongs)
  const color = (song: { id: string }) => colors(song).color
  const coverUrl = started && !started.bridge
    ? getCover(mix && mix.elapsed >= mix.total / 2 ? mix.to.id : started.song.id)?.url
    : undefined
  const [verb, action] = playback?.state === 'playing' ? ['Pausar', 'pause'] as const : ['Tocar', 'play'] as const
  const cannotPlay = action === 'play' ? blocked.play : undefined
  const sound = ({ id }: { id: string }) => ({ id, ...colors({ id }) })
  const editableSong = started && !started.bridge ? started.song : undefined
  const editableSongId = editableSong?.id.trim() ? editableSong.id : undefined
  const [editingSongId, setEditingSongId] = useState<string>()
  const editing = !!editableSongId && editingSongId === editableSongId
  const editButtonRef = useRef<HTMLButtonElement>(null)
  const wasEditing = useRef(false)
  const openEdit = useCallback(() => {
    if (editableSongId) setEditingSongId(editableSongId)
  }, [editableSongId])
  const closeEdit = useCallback(() => setEditingSongId(undefined), [])
  useEffect(() => {
    if (editingSongId && editingSongId !== editableSongId) setEditingSongId(undefined)
  }, [editingSongId, editableSongId])
  useLayoutEffect(() => {
    if (wasEditing.current && !editing && editButtonRef.current?.isConnected) editButtonRef.current.focus()
    wasEditing.current = editing
  }, [editing])
  return <section className="panel player" aria-label="Reprodução">
    {started && levels && <Bars levels={levels} playing={started.state === 'playing'}
      song={sound(started.song)} next={mix && sound(mix.to)} part={end ? Math.min(1, point / end) : 0} />}
    <div className="now">
      {started ? <Now playback={started} color={color} coverUrl={coverUrl} editing={editing} editButtonRef={editButtonRef} onEdit={openEdit} /> : <Preparing playback={playback} queue={queue} />}
      {editing && editableSong && <SongEdit key={editableSong.id} song={editableSong} act={act} onClose={closeEdit} />}
      {cannotPlay && <small className="below" id={whyPlay}>{cannotPlay}</small>}
    </div>
    {/* The big one stays in the middle, also when it is alone. */}
    <div className="controls">
      {started && <div className="before">
        <IconButton name="Aleatório" icon={Shuffle} className="icon shuffle" aria-pressed={!!shuffle} onClick={() => act({ type: 'setShuffle', on: !shuffle })}>
          {shuffle && <span className="dot" />}</IconButton>
        <IconButton name="Voltar ao começo" icon={SkipBack}
          blocked={started.state === 'stopped' ? 'Toque a música para poder voltar ao começo.' : undefined}
          onClick={() => act({ type: 'previous' })} />
      </div>}
      <IconButton name={verb} icon={action === 'play' ? Play : Pause} className="primary round" blocked={cannotPlay} reasonId={whyPlay}
        onClick={() => act({ type: action })} />
      {started && <ChangeButton name="Próxima" icon={SkipForward} blocked={blocked.next} coming={coming} change={change} />}
    </div>
    {started && !mix && <div className="next">
      <small>A seguir</small>
      <p className="title name">{next ? [next.name, next.artist].filter(Boolean).join(' · ') : 'Nada na fila ainda'}</p>
      {bridge && <div className="next-change">
        <BridgeLink bridge={bridge} nextSongId={next?.id} editing={editingNext} compact act={act} />
      </div>}
      {!bridge && next?.ready && <div className="next-change">
        {next.transition
          ? <Action blocked={next.blocked} quiet data-tip={next.blocked}
            aria-label={`Próxima transição · ${shortTransition(next.transition)}, para ${next.name}`}
            aria-expanded={editingNext}
            onClick={() => act(editingNext ? { type: 'cancelTransition' } : { type: 'editTransition', songId: next.id })}>
            Transição · {shortTransition(next.transition)}</Action>
          : next.transitionBlocked && <small>{next.transitionBlocked}</small>}
      </div>}
    </div>}
    {started && <div className="progress">
      <span className="number">{clock(point)}</span>
      {/* In a change, the color of the song that comes in takes the place of the other. */}
      <div className={mix ? 'bar mixing' : 'bar'} style={{ color: color(started.song) }} {...bar} data-tip={waits}
        aria-describedby={waits && help}>
        {!!end && <i style={{ width: Math.min(1, point / end) * 100 + '%', color: mix && color(mix.to) }} />}
      </div>
      {/* The length that who hears the screen gets in words. */}
      {end !== undefined && <span className="number">{clock(mix?.transition.seconds ?? end)}</span>}
      {output && <Volume output={output} act={act} />}
      {waits && <span className="spoken" id={help}>{waits}</span>}
    </div>}
    {started && <PlayerMashupWork act={act} />}
  </section>
}
