// Development page with every scene of the Sala: `npm run scenes`, or scenes.html?cena=mixing for a single one.
// scenes.html?testar runs the tests of the screen that need a real page, the same ones of the self-test program.
// It answers a few actions with made-up results, so the focus and the keys can be tried without the engine.
// `npm run build` starts from index.html and never sees this file.
import { StrictMode, useCallback, useReducer, useState } from 'react'
import { createRoot } from 'react-dom/client'
import { Button } from '../components/Button'
import { SaveQuestion } from '../components/SaveQuestion'
import { Room } from './Room'
import { preview } from './rules'
import { choices, scenes } from './scenes'
import { testScreen } from '../selfTest/testScreen'
import type { Notice, RoomAction, RoomState, Transition } from './state'
import { longTransition } from './texts'
import './gallery.css'

type Scene = keyof typeof scenes
type Demo = { state: RoomState, past: RoomState[], future: RoomState[] }

const offered = scenes.editing.state.editor.suggestion

/** The state after an edit, which can be undone. Any edit takes the suggestion away, because it may no longer hold. */
function edit(state: RoomState, action: RoomAction): RoomState | undefined {
  const { queue, suggestion, editor } = state
  const done = (queue: RoomState['queue'], text?: string): RoomState => ({
    ...state, queue, editor: undefined, suggestion: undefined,
    notices: text ? [{ id: text, tone: 'success', text, actions: ['undo'] }] : [],
  })
  const change = (songId: string, transition: Transition) =>
    done(queue.map(s => s.id === songId ? { ...s, transition } : s), `Transição mudada para ${longTransition(transition)}.`)
  if (action.type === 'moveSong')
    return done(preview(queue, action).songs.map(s => s.id === action.songId ? { ...s, fixed: true } : s))
  if (action.type === 'removeSong')
    return done(queue.filter(s => s.id !== action.songId),
      `${queue.find(s => s.id === action.songId)?.name} saiu da fila. O arquivo continua no computador.`)
  if (action.type === 'applyTransition') {
    const { type, beats } = action.transition
    const seconds = choices[type].durations.find(d => d.beats === beats)?.seconds ?? 0
    return change(action.songId, { type, beats, seconds })
  }
  if (action.type !== 'acceptSuggestion') return
  if (editor?.suggestion) return change(editor.songId, editor.suggestion.transition)
  if (!suggestion) return
  const { song, transition } = suggestion
  return done(preview(queue, { songId: song.id }).songs.map(s => s.id === song.id ? { ...s, fixed: true, transition } : s),
    `${song.name} ficou em primeiro. ${longTransition(transition)}.`)
}

/** What changes on the screen without being an edit. */
function look(state: RoomState, action: RoomAction): Partial<RoomState> | undefined {
  const { playback, queue, notices, editor } = state
  switch (action.type) {
    case 'play': case 'pause':
      return playback && { playback: { ...playback, state: action.type === 'play' ? 'playing' : 'paused' } }
    case 'seek': return playback && { playback: { ...playback, position: action.seconds } }
    case 'dismissNotice': return { notices: notices.filter(n => n.id !== action.noticeId) }
    case 'cancelTransition': return { editor: undefined }
    case 'editTransition': {
      const place = queue.findIndex(s => s.id === action.songId)
      const { transition } = queue[place]
      return transition && { editor: { songId: action.songId, from: queue[place - 1]?.name ?? playback?.song.name ?? '', transition,
        choices, suggestion: transition.type === 'bassSwap' ? undefined : offered } }
    }
    case 'dismissSuggestion': {
      if (editor) return { editor: { ...editor, suggestion: undefined } }
      const text = `Sugestão dispensada. ${queue[0].name} continua em primeiro.`
      const notice: Notice = { id: text, tone: 'info', text }
      return { suggestion: undefined, notices: [notice] }
    }
    case 'setSuggestions': return { suggestionsOn: action.on, notices: [],
      suggestion: action.on && queue[1] ? { ...scenes.playing.state.suggestion!, song: queue[1] } : undefined }
  }
}

function answer(demo: Demo, action: RoomAction | { type: 'open', scene: Scene }): Demo {
  const { state, past, future } = demo
  const { playback } = state
  if (action.type === 'open') return { state: scenes[action.scene].state, past: [], future: [] }
  // Undoing an edit leaves the music as it is.
  if (action.type === 'undo' && past.length)
    return { state: { ...past[0], playback }, past: past.slice(1), future: [state, ...future] }
  if (action.type === 'redo' && future.length)
    return { state: { ...future[0], playback }, past: [state, ...past], future: future.slice(1) }
  const next = edit(state, action)
  // Undoing an edit does not open the editor again.
  return next ? { state: next, past: [{ ...state, editor: undefined }, ...past], future: [] }
    : { ...demo, state: { ...state, ...look(state, action) } }
}

const search = new URLSearchParams(location.search)
const asked = search.get('cena') ?? ''
const first = Object.hasOwn(scenes, asked) ? asked as Scene : 'playing'

function Gallery() {
  const [scene, setScene] = useState<Scene>(first)
  const [last, setLast] = useState('')
  const [asking, setAsking] = useState(first === 'closing')
  const [{ state }, send] = useReducer(answer, { state: scenes[first].state, past: [], future: [] })
  const act = useCallback((action: RoomAction) => {
    setLast(JSON.stringify(action))
    send(action)
  }, [])
  return <>
    <nav className="scenes">
      <label>Cena <select value={scene} onChange={event => {
        const next = event.target.value as Scene
        setScene(next)
        setAsking(next === 'closing')
        send({ type: 'open', scene: next })
        history.replaceState(null, '', '?cena=' + next)
      }}>{Object.entries(scenes).map(([id, { title }]) => <option key={id} value={id}>{title}</option>)}</select></label>
      {scene === 'closing' && <Button variant="outline" onClick={() => setAsking(true)}>Fechar o app</Button>}
      <span>Sem áudio. Último pedido: <output>{last || 'nenhum'}</output></span>
    </nav>
    <Room key={scene} state={state} act={act} />
    <SaveQuestion open={asking} onAnswer={answer => {
      setLast(answer)
      setAsking(false)
    }} />
  </>
}

const root = document.getElementById('root')!
if (search.has('testar')) void testScreen().then(wrong => { root.innerText = wrong.join('\n') || 'Tudo certo.' })
else createRoot(root).render(<StrictMode><Gallery /></StrictMode>)
