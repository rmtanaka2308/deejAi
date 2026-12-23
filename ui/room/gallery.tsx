// Development page with every scene of the Sala: `npm run scenes`, or scenes.html?cena=mixing for a single one.
// It answers a few actions with made-up results, so the focus and the keys can be tried without the engine.
// `npm run build` starts from index.html and never sees this file.
import { StrictMode, useCallback, useReducer, useState } from 'react'
import { createRoot } from 'react-dom/client'
import { Room } from './Room'
import { preview } from './rules'
import { scenes } from './scenes'
import type { Notice, RoomAction, RoomState } from './state'
import './gallery.css'

type Scene = keyof typeof scenes
type Demo = { state: RoomState, past: RoomState[], future: RoomState[] }

function edit(state: RoomState, action: RoomAction): RoomState | undefined {
  const say = (text: string): Notice[] => [{ id: text, tone: 'success', text, actions: ['undo'] }]
  if (action.type === 'moveSong') {
    const queue = preview(state.queue, action).songs.map(s => s.id === action.songId ? { ...s, fixed: true } : s)
    return { ...state, queue, notices: [] }
  }
  if (action.type === 'removeSong') {
    const name = state.queue.find(s => s.id === action.songId)?.name
    return { ...state, queue: state.queue.filter(s => s.id !== action.songId),
      notices: say(`${name} saiu da fila. O arquivo continua no computador.`) }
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
  if ((action.type === 'play' || action.type === 'pause') && playback)
    return { ...demo, state: { ...state, playback: { ...playback, state: action.type === 'play' ? 'playing' : 'paused' } } }
  if (action.type === 'dismissNotice')
    return { ...demo, state: { ...state, notices: state.notices.filter(n => n.id !== action.noticeId) } }
  const next = edit(state, action)
  return next ? { state: next, past: [state, ...past], future: [] } : demo
}

const asked = new URLSearchParams(location.search).get('cena') ?? ''
const first = Object.hasOwn(scenes, asked) ? asked as Scene : 'playing'

function Gallery() {
  const [scene, setScene] = useState<Scene>(first)
  const [last, setLast] = useState('')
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
        send({ type: 'open', scene: next })
        history.replaceState(null, '', '?cena=' + next)
      }}>{Object.entries(scenes).map(([id, { title }]) => <option key={id} value={id}>{title}</option>)}</select></label>
      <span>Sem áudio. Último pedido: <output>{last || 'nenhum'}</output></span>
    </nav>
    <Room key={scene} state={state} act={act} />
  </>
}

createRoot(document.getElementById('root')!).render(<StrictMode><Gallery /></StrictMode>)
