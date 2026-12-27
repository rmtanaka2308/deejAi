import { useCallback, useEffect, useMemo, useRef, useState, type DragEvent } from 'react'
import type { Scene } from './bars'
import { Header } from './Header'
import { Notices } from './Notices'
import { Player } from './Player'
import { AddSongs, Queue } from './Queue'
import { allNotices, announcement, changeIsComing, queueSuggestion, screenKey } from './rules'
import type { RoomAction, RoomState } from './state'
import { Tip } from './Tip'
import { useSongChange } from './useSongChange'
import './room.css'

/**
 * The whole Sala screen. Keep `act` the same function between renders, or a long queue is drawn on every tick.
 * `levels` gives how strong a song is now. Without it, the player has no bars.
 */
export function Room({ state, act, levels }: { state: RoomState, act: (action: RoomAction) => void, levels?: Scene['levels'] }) {
  const { project, blocked, output, playback, played, queue, suggestionsOn, automaticOrder, shuffle, dropping, editor } = state
  // The same list while nothing in it changes, or the queue is drawn on every tick.
  const { copyProblem, missing, allMissing } = project ?? {}
  const notices = useMemo(() => allNotices(state.notices, { copyProblem, missing, allMissing }),
    [state.notices, copyProblem, missing, allMissing])
  const [spoken, setSpoken] = useState('')
  // Readers skip a text equal to the last one, so a repeated one gains an invisible difference.
  const say = useCallback((text: string) => setSpoken(last => last === text ? text + '\u00a0' : text), [])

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

  const files = (event: DragEvent) => event.dataTransfer.types.includes('Files')
  const empty = !playback && !queue.length
  const canUndo = !blocked.undo
  return <div className={dropping ? 'room dropping' : 'room'}
    onDragEnter={event => { if (files(event)) act({ type: 'addDragged' }) }}
    // Or the browser would leave the app to open a file dropped too soon.
    onDragOver={event => { if (files(event)) event.preventDefault() }}
    onDrop={event => { if (files(event)) event.preventDefault() }}>
    <Header project={project} blocked={blocked} act={act} />
    {empty ? <section className="empty stack" aria-label="Começar">
      <Notices notices={notices} canUndo={canUndo} act={act} />
      <h2 className="display">Comece com suas músicas</h2>
      <p>Arraste arquivos ou uma pasta para cá. A Sala {automaticOrder && 'escolhe a ordem e '}mistura as músicas.</p>
      <div className="row"><AddSongs act={act} /></div>
    </section> : <>
      <Player playback={playback} queue={queue} blocked={blocked} output={output} shuffle={shuffle} levels={levels} coming={coming} change={change} act={act} />
      <Queue queue={queue} played={played} current={(playback?.mix?.to ?? playback?.song)?.id} notices={notices} canUndo={canUndo}
        counting={!!playback && playback.state !== 'stopped'} automaticOrder={automaticOrder} shuffle={shuffle}
        suggestionsOn={suggestionsOn} suggestion={queueSuggestion(state)} editor={editor}
        coming={coming} change={change} act={act} say={say} />
    </>}
    <p className="spoken" role="status">{spoken}</p>
    <Tip />
  </div>
}
