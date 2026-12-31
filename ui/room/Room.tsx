import { useCallback, useContext, useEffect, useLayoutEffect, useMemo, useRef, useState, useSyncExternalStore, type DragEvent } from 'react'
import { AudioOutputs } from './AudioOutputs'
import { canReachLocalAudio, fetchAudioState, playCueSlice, stopCue, type AudioOutputsState, type CueSliceRequest } from './audioCue'
import { Automatic, AutoMode } from './AutoMode'
import type { Scene } from './bars'
import { Header } from './Header'
import { LyricsPanel, type MashupLyrics } from './LyricsPanel'
import { MashupChoice, MashupNow, MashupProgress } from './Mashup'
import { Notices } from './Notices'
import { Player } from './Player'
import { AddSongs, Queue } from './Queue'
import type { LiveLyricsState } from './LyricsWindow'
import { coverSnapshot, getCover, subscribeCovers } from './covers'
import { allNotices, announcement, changeIsComing, nextSongOf, queueSuggestion, screenKey, songsOf } from './rules'
import { songColorPairs } from './songColors'
import { SongAbout } from './SongAbout'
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
  const mashupSongs = useMemo(() => songsOf({ playback: song && { song, mix: to && { to } }, queue }), [song, to, queue])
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
  const [songAboutOpen, setSongAboutOpen] = useState(false)
  const [audioOutputsOpen, setAudioOutputsOpen] = useState(false)
  const [audioState, setAudioState] = useState<AudioOutputsState | null>(null)
  const lastVoiceRef = useRef<{ songId: string, fileTime: number } | undefined>(undefined)
  // Readers skip a text equal to the last one, so a repeated one gains an invisible difference.
  const say = useCallback((text: string) => setSpoken(last => last === text ? text + '\u00a0' : text), [])
  const toggleLyrics = useCallback(() => setLyricsOpen(was => !was), [])
  const closeLyrics = useCallback(() => setLyricsOpen(false), [])
  const toggleSongAbout = useCallback(() => setSongAboutOpen(was => !was), [])
  const closeSongAbout = useCallback(() => setSongAboutOpen(false), [])
  const toggleAudioOutputs = useCallback(() => setAudioOutputsOpen(was => !was), [])
  const closeAudioOutputs = useCallback(() => setAudioOutputsOpen(false), [])
  const handlePlayCue = useCallback(async (request: CueSliceRequest) => {
    const next = await playCueSlice(request)
    if (next) setAudioState(next)
    return next
  }, [])
  const handleStopCue = useCallback(async () => {
    const next = await stopCue()
    if (next) setAudioState(next)
    return next
  }, [])
  // Probe local audio outputs once on mount when running under a real HTTP/WebView origin.
  useEffect(() => {
    if (!canReachLocalAudio()) return
    const controller = new AbortController()
    void fetchAudioState({ signal: controller.signal }).then(next => {
      if (!controller.signal.aborted && next) setAudioState(next)
    })
    return () => controller.abort()
  }, [])
  // While a headphone cue preview is active, poll gently so progress and natural completion stay in sync.
  const isCuePlaying = Boolean(audioState?.cuePlaying)
  useEffect(() => {
    if (!isCuePlaying || !canReachLocalAudio()) return
    const controller = new AbortController()
    const timer = setInterval(() => {
      void fetchAudioState({ signal: controller.signal }).then(next => {
        if (!controller.signal.aborted && next) setAudioState(next)
      })
    }, 500)
    return () => {
      clearInterval(timer)
      controller.abort()
    }
  }, [isCuePlaying])
  const popoutLyrics = useCallback(() => {
    setLyricsOpen(false)
    window.open('/?view=lyrics', '_blank')
  }, [])
  const pairsOf = songColorPairs(songs)
  const colorOf = (s: { id: string }) => pairsOf(s).color
  if (playback && !playback.bridge) {
    lastVoiceRef.current = { songId: playback.song.id, fileTime: playback.fileTime ?? playback.position }
  }
  const inSecondHalf = !!playback?.mix && playback.mix.elapsed >= playback.mix.total / 2
  let lyricSong = inSecondHalf ? playback?.mix?.to : playback && !playback.bridge ? playback.song : undefined
  let lyricTime = inSecondHalf ? (playback?.mix?.fileTime ?? playback?.mix?.elapsed) : (playback?.fileTime ?? playback?.position)
  let lyricAccent = lyricSong ? colorOf(lyricSong) : undefined
  let mashupLyrics: MashupLyrics | undefined
  let leftSong = playback?.song
  let rightSong = playback?.mix?.to ?? nextSong
  if (playback?.bridge) {
    const voiceSong = [...played ?? []].reverse().find(s => s.name === playback.bridge!.voice)
      ?? { id: `${playback.song.id}:voice`, name: playback.bridge.voice }
    const baseSong = (nextSong?.name === playback.bridge.base ? nextSong : queue.find(s => s.name === playback.bridge!.base))
      ?? { id: `${playback.song.id}:base`, name: playback.bridge.base }
    const bridgeLen = playback.length ?? 24
    const voiceStart = lastVoiceRef.current?.songId === voiceSong.id
      ? lastVoiceRef.current.fileTime
      : Math.max(0, (voiceSong.seconds ?? bridgeLen) - bridgeLen)
    const voiceColor = colorOf(voiceSong)
    const baseColor = colorOf(baseSong)
    mashupLyrics = { voice: voiceSong, base: baseSong, voiceColor, baseColor, voiceStart, voiceEnd: voiceStart + bridgeLen }
    lyricSong = voiceSong
    lyricTime = voiceStart + playback.position
    lyricAccent = voiceColor
    leftSong = voiceSong
    rightSong = baseSong
  }
  const aboutSong = lyricSong ?? nextSong ?? (queue[0]?.bridge ? { name: queue[0].bridge.voice } : undefined)
  const covers = useSyncExternalStore(subscribeCovers, coverSnapshot, coverSnapshot)
  const position = playback?.mix?.elapsed ?? playback?.position
  const duration = playback?.mix?.total ?? playback?.length ?? playback?.song.seconds
  const buildLivePayload = (): LiveLyricsState & { type: 'state' } => ({
    position, duration,
    type: 'state' as const,
    song: lyricSong,
    fileTime: lyricTime,
    accentColor: lyricAccent,
    mashup: mashupLyrics,
    playing: playback?.state === 'playing',
    left: leftSong && { id: leftSong.id, name: leftSong.name, artist: leftSong.artist, coverUrl: getCover(leftSong.id)?.url, ...pairsOf(leftSong) },
    right: rightSong && { id: rightSong.id, name: rightSong.name, artist: rightSong.artist, coverUrl: getCover(rightSong.id)?.url, ...pairsOf(rightSong) },
    barSong: playback?.song ? { id: playback.song.id, ...pairsOf(playback.song) } : undefined,
    barNext: playback?.mix?.to ? { id: playback.mix.to.id, ...pairsOf(playback.mix.to) } : undefined,
    barPart: playback?.mix?.total ? Math.min(1, playback.mix.elapsed / playback.mix.total) : 0,
  })
  // Keep any separate lyrics window live-synced via BroadcastChannel (and handle transport controls from it).
  const liveLyricsRef = useRef({ buildLivePayload, act, levels, playback })
  liveLyricsRef.current = { buildLivePayload, act, levels, playback }
  const channelRef = useRef<BroadcastChannel | null>(null)
  const [popoutConnected, setPopoutConnected] = useState(false)
  useEffect(() => {
    if (typeof BroadcastChannel === 'undefined') return
    const ch = new BroadcastChannel('deejai.lyrics.live')
    channelRef.current = ch
    ch.onmessage = event => {
      if (event.data?.type === 'hello') {
        setPopoutConnected(true)
        ch.postMessage(liveLyricsRef.current.buildLivePayload())
      } else if (event.data?.type === 'bye') {
        setPopoutConnected(false)
      } else if (event.data?.type === 'act') {
        const kind = event.data.action
        if (kind === 'previous' || kind === 'play' || kind === 'pause' || kind === 'next')
          liveLyricsRef.current.act({ type: kind })
      }
    }
    return () => {
      ch.close()
      channelRef.current = null
    }
  }, [])
  useEffect(() => {
    if (popoutConnected) channelRef.current?.postMessage(buildLivePayload())
  }, [popoutConnected, covers, position, duration, lyricSong, lyricTime, lyricAccent, mashupLyrics, playback?.state, leftSong?.id, rightSong?.id])
  useEffect(() => {
    if (!popoutConnected || !levels) return
    const timer = setInterval(() => {
      const { playback: pb, levels: read } = liveLyricsRef.current
      if (!pb || !read || pb.state !== 'playing') return
      const main = read(pb.song.id)
      const nextLv = pb.mix?.to ? read(pb.mix.to.id) : undefined
      if (main || nextLv) {
        channelRef.current?.postMessage({
          type: 'levels',
          songId: pb.song.id,
          main: main ? Array.from(main) : undefined,
          nextId: pb.mix?.to?.id,
          next: nextLv ? Array.from(nextLv) : undefined,
        })
      }
    }, 50)
    return () => clearInterval(timer)
  }, [popoutConnected, levels])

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
    <Header project={project} blocked={blocked} lyricsOpen={lyricsOpen} onToggleLyrics={toggleLyrics}
      songAboutOpen={songAboutOpen} onToggleSongAbout={toggleSongAbout}
      audioOutputsOpen={audioOutputsOpen} onToggleAudioOutputs={toggleAudioOutputs}
      cueActive={Boolean(audioState?.cueDevice)} cuePlaying={isCuePlaying} act={act} />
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
        <MashupChoice
          pairs={mashup.pairs}
          mashups={mashupIds}
          songs={mashupSongs}
          currentId={nowSong?.id}
          nextId={nextSong?.id}
          playbackPosition={playback?.mix ? (playback.mix.fileTime ?? playback.mix.elapsed) : (playback?.fileTime ?? playback?.position)}
          audioState={audioState}
          onPlayCue={handlePlayCue}
          onStopCue={handleStopCue}
          act={act}
          say={say}
        />
      </section>
      : <Queue queue={queue} played={played} current={(to ?? song)?.id} notices={notices} canUndo={canUndo}
        busy={work && mashupWaits(work)} counting={!!playback && playback.state !== 'stopped'} automaticOrder={automaticOrder} shuffle={shuffle}
        suggestionsOn={suggestionsOn} suggestion={queueSuggestion(state)} editor={editor}
        cueDeviceActive={Boolean(audioState?.cueDevice)} cuePlayingSongId={audioState?.cuePlaying?.songId}
        onPlayCue={handlePlayCue} onStopCue={handleStopCue}
        readSpectrum={readSpectrum} coming={coming} change={change} act={act} say={say} />}
    </>}
    <p className="spoken" role="status">{spoken}</p>
    {songAboutOpen && <SongAbout song={aboutSong} onClose={closeSongAbout} />}
    {audioOutputsOpen && <AudioOutputs state={audioState} onStateChange={setAudioState} onClose={closeAudioOutputs} />}
    <Tip />
  </div>
  return <MashupNow value={work}>
    {lyricsOpen ? <div className="room-shell">
      <LyricsPanel song={lyricSong} fileTime={lyricTime} accentColor={lyricAccent} mashup={mashupLyrics} onPopout={popoutLyrics} onClose={closeLyrics} />
      {main}
    </div> : main}
  </MashupNow>
}
