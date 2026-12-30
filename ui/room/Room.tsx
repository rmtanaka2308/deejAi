import { useCallback, useContext, useEffect, useLayoutEffect, useMemo, useRef, useState, type DragEvent } from 'react'
import { Automatic, AutoMode } from './AutoMode'
import type { Scene } from './bars'
import { Header } from './Header'
import { LyricsPanel } from './LyricsPanel'
import { MashupChoice, MashupNow, MashupProgress } from './Mashup'
import { Notices } from './Notices'
import { Player } from './Player'
import { AddSongs, Queue } from './Queue'
import { allNotices, announcement, changeIsComing, nextSongOf, queueSuggestion, screenKey, songsOf } from './rules'
import type { RoomAction, RoomState } from './state'
import { mashupWaits } from './texts'
import { Tip } from './Tip'
import { useLateClick } from './useLateClick'
import { useSongChange } from './useSongChange'
import type { SpectrumReader } from './waveform'
import './room.css'

/**
 * The whole Sala screen. Keep `act` the same function between renders, or a long queue is drawn on every tick.
 * `levels` gives how strong a song is now. Without it, the player has no bars.
 */
export function Room({ state, act, levels, readSpectrum }: {
  state: RoomState, act: (action: RoomAction) => void, levels?: Scene['levels'], readSpectrum?: SpectrumReader
}) {
  const { project, blocked, output, playback, played, queue, suggestionsOn, shuffle, dropping, editor, mashup } = state
  const automaticOrder = !useContext(Automatic)?.mode?.on && state.automaticOrder
  // The same lists while nothing in them changes, or the queue and the choice of a mashup are drawn on every tick.
  const { copyProblem, missing, allMissing } = project ?? {}
  const notices = useMemo(() => allNotices(state.notices, { copyProblem, missing, allMissing }),
    [state.notices, copyProblem, missing, allMissing])
  const song = playback?.song, to = playback?.mix?.to
  const songs = useMemo(() => songsOf({ played, playback: song && { song, mix: to && { to } }, queue }), [played, song, to, queue])
  const nowSong = to ?? song
  const nextSong = nextSongOf(queue)
  const choosingMashups = mashup?.kind === 'choosing' ? mashup.mashups : undefined
  const mashupIds = useMemo(() => {
    const bridges = [
      ...(!to && playback?.bridge && song ? [song.id] : []),
      ...queue.filter(item => item.bridge).map(item => item.id),
    ]
    if (!bridges.length) return choosingMashups
    return [...new Set([...choosingMashups ?? [], ...bridges])]
  }, [choosingMashups, to, playback?.bridge, song, queue])
  const [spoken, setSpoken] = useState('')
  const [lyricsOpen, setLyricsOpen] = useState(false)
  // Readers skip a text equal to the last one, so a repeated one gains an invisible difference.
  const say = useCallback((text: string) => setSpoken(last => last === text ? text + '\u00a0' : text), [])
  const toggleLyrics = useCallback(() => setLyricsOpen(was => !was), [])
  const closeLyrics = useCallback(() => setLyricsOpen(false), [])
  const inSecondHalf = !!playback?.mix && playback.mix.elapsed >= playback.mix.total / 2
  const lyricSong = inSecondHalf ? playback?.mix?.to : playback && !playback.bridge ? playback.song : undefined
  const lyricTime = inSecondHalf ? (playback?.mix?.fileTime ?? playback?.mix?.elapsed) : (playback?.fileTime ?? playback?.position)

  const change = useSongChange(state, act, say)
  const coming = changeIsComing(state)

  const before = useRef(state)
  useEffect(() => {
    const text = announcement(before.current, state)
    before.current = state
    if (text) say(text)
  }, [state, say])

  useEffect(() => {
    function onKeyDown(event: KeyboardEvent) {
      const target = event.target instanceof Element ? event.target : document.body
      if (event.defaultPrevented || target.closest('input:not([type="range"]), textarea, [contenteditable]')) return
      const action = screenKey(event, !!target.closest('button, a, select, summary, input'), state)
      if (!action) return
      event.preventDefault()
      act(action)
    }
    addEventListener('keydown', onKeyDown)
    return () => removeEventListener('keydown', onKeyDown)
  }, [state, act])

  const work = mashup?.kind === 'making' ? mashup : undefined
  const isChoosing = mashup?.kind === 'choosing', wasChoosing = useRef(false)
  const screen = useRef<HTMLDivElement>(null), lateClick = useLateClick()
  useLayoutEffect(() => {
    // The choice left with the control that had the focus, and the button that opened it is back.
    if (wasChoosing.current && !isChoosing && document.activeElement === document.body)
      screen.current!.querySelector<HTMLElement>('.mashup')?.focus()
    wasChoosing.current = isChoosing
  }, [isChoosing])

  const files = (event: DragEvent) => event.dataTransfer.types.includes('Files')
  const empty = !playback && !queue.length
  const canUndo = !blocked.undo
  const main = <div ref={screen} className={dropping ? 'room dropping' : 'room'} {...lateClick}
    onDragEnter={event => { if (files(event)) act({ type: 'addDragged' }) }}
    // Or the browser would leave the app to open a file dropped too soon.
    onDragOver={event => { if (files(event)) event.preventDefault() }}
    onDrop={event => { if (files(event)) event.preventDefault() }}>
    <Header project={project} blocked={blocked} lyricsOpen={lyricsOpen} onToggleLyrics={toggleLyrics} act={act} />
    {empty ? <section className="empty stack" aria-label="Começar">
      <Notices notices={notices} canUndo={canUndo} act={act} />
      <MashupProgress act={act} />
      <h2 className="display">Comece com suas músicas</h2>
      <p>Arraste arquivos ou uma pasta para cá. A Sala {automaticOrder && 'escolhe a ordem e '}mistura as músicas.</p>
      <div className="row"><AddSongs act={act} /></div>
      <AutoMode shuffle={shuffle} />
    </section> : <>
      <Player playback={playback} queue={queue} blocked={blocked} output={output} shuffle={shuffle} editorSongId={editor?.songId} levels={levels} coming={coming} change={change} act={act} />
      {mashup?.kind === 'choosing' ? <section className="queue" aria-label="Fila">
        <div className="row"><AutoMode shuffle={shuffle} /></div>
        <Notices notices={notices} canUndo={canUndo} act={act} />
        <MashupChoice pairs={mashup.pairs} mashups={mashupIds} songs={songs} currentId={nowSong?.id} nextId={nextSong?.id} act={act} say={say} />
      </section>
      : <Queue queue={queue} played={played} current={(to ?? song)?.id} notices={notices} canUndo={canUndo}
        busy={work && mashupWaits(work)} counting={!!playback && playback.state !== 'stopped'} automaticOrder={automaticOrder} shuffle={shuffle}
        suggestionsOn={suggestionsOn} suggestion={queueSuggestion(state)} editor={editor}
        readSpectrum={readSpectrum} coming={coming} change={change} act={act} say={say} />}
    </>}
    <p className="spoken" role="status">{spoken}</p>
    <Tip />
  </div>
  return <MashupNow value={work}>
    {lyricsOpen ? <div className="room-shell">
      <LyricsPanel song={lyricSong} fileTime={lyricTime} onClose={closeLyrics} />
      {main}
    </div> : main}
  </MashupNow>
}
