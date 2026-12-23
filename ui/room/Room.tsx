import { useCallback, useEffect, useRef, useState, type DragEvent } from 'react'
import { Header } from './Header'
import { Notices } from './Notices'
import { Player } from './Player'
import { AddSongs, Queue } from './Queue'
import { announcement, queueSuggestion, screenKey } from './rules'
import type { RoomAction, RoomState } from './state'
import './room.css'

/** The whole Sala screen. Keep `act` the same function between renders, or a long queue is drawn on every tick. */
export function Room({ state, act }: { state: RoomState, act: (action: RoomAction) => void }) {
  const { project, blocked, playback, queue, notices, suggestionsOn, editor } = state
  const [spoken, setSpoken] = useState('')
  const [dropping, setDropping] = useState(false)
  // Readers skip a text equal to the last one, so a repeated one gains an invisible difference.
  const say = useCallback((text: string) => setSpoken(last => last === text ? text + '\u00a0' : text), [])

  const before = useRef(state)
  useEffect(() => {
    const text = announcement(before.current, state)
    before.current = state
    if (text) say(text)
  }, [state, say])

  useEffect(() => {
    function onKeyDown(event: KeyboardEvent) {
      const target = event.target instanceof Element ? event.target : document.body
      if (event.defaultPrevented || target.closest('input, textarea, [contenteditable]')) return
      const action = screenKey(event, !!target.closest('button, a, select, summary'), state)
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
    onDragOver={event => {
      if (!files(event)) return
      event.preventDefault()
      setDropping(true)
    }}
    onDragLeave={event => { if (!event.currentTarget.contains(event.relatedTarget as Node | null)) setDropping(false) }}
    onDrop={event => {
      setDropping(false)
      if (!files(event)) return
      event.preventDefault()
      act({ type: 'dropFiles', data: event.dataTransfer })
    }}>
    <Header project={project!} blocked={blocked} act={act} />
    {empty ? <section className="empty stack" aria-label="Começar">
      <Notices notices={notices} canUndo={canUndo} act={act} />
      <h2 className="display">Comece com suas músicas</h2>
      <p>Arraste arquivos ou uma pasta para cá. A Sala escolhe a ordem e mistura as músicas.</p>
      <div className="row"><AddSongs act={act} primary /></div>
    </section> : <>
      <Player playback={playback} queue={queue} blocked={blocked} act={act} />
      <Queue queue={queue} notices={notices} canUndo={canUndo} counting={!!playback && playback.state !== 'stopped'}
        suggestionsOn={suggestionsOn} suggestion={queueSuggestion(state)} editor={editor} act={act} say={say} />
    </>}
    <p className="spoken" role="status">{spoken}</p>
  </div>
}
