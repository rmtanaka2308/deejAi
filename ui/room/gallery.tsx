// Development page with every scene of the Sala: `npm run scenes`, or scenes.html?cena=mixing for a single one.
// scenes.html?testar runs the tests of the screen that need a real page, the same ones of the self-test program, and
// scenes.html?testar=chat only one of its parts.
// It answers a few actions with made-up results, so the focus and the keys can be tried without the engine.
// `npm run build` starts from index.html and never sees this file.
import { StrictMode, useCallback, useEffect, useReducer, useState } from 'react'
import { createRoot } from 'react-dom/client'
import { answerChat } from '../chat/demo'
import { chatScenes } from '../chat/scenes'
import type { ChatState } from '../chat/state'
import { Button } from '../components/Button'
import { ChatDock } from '../components/ChatDock'
import { RecoveryQuestion } from '../components/RecoveryQuestion'
import { SaveQuestion } from '../components/SaveQuestion'
import { VersionQuestion } from '../components/VersionQuestion'
import type { ChatOperation, SongSpectrum } from '../contract.generated'
import { Room } from './Room'
import { preview, songsOf } from './rules'
import { choices, scenes } from './scenes'
import { testScreen, type ScreenPart } from '../selfTest/testScreen'
import type { Notice, RoomAction, RoomState, Transition } from './state'
import { longTransition } from './texts'
import './gallery.css'

/** Deterministic synthetic spectrum for dev gallery previews only (never imported by the app). */
function demoSpectrum(mediaId: string, range: { startSample: number, endSample: number }): Promise<SongSpectrum> {
  const sampleRate = 48000, stepsPerSecond = 30, bars = 12, unitDb = 0.3
  const firstStep = Math.floor((range.startSample / sampleRate) * stepsPerSecond)
  const lastStep = Math.ceil((range.endSample / sampleRate) * stepsPerSecond)
  const seed = mediaId === 'demo-in' ? 1.7 : 0.3
  const bytes: number[] = []
  for (let step = firstStep; step < lastStep; ++step) {
    const beat = (step / stepsPerSecond) * 2
    const pulse = Math.exp(-3.8 * (beat - Math.floor(beat)))
    const wave = 0.45 + 0.45 * pulse + 0.1 * Math.sin(beat * 2.3 + seed)
    for (let b = 0; b < bars; ++b) {
      const noise = 0.65 + 0.35 * Math.abs(Math.sin(step * 17.3 + b * 4.1 + seed))
      const db = Math.min(58, Math.max(8, 52 * wave * noise * (1 - b * 0.035)))
      bytes.push(Math.round(db / unitDb))
    }
  }
  const levels = btoa(String.fromCharCode(...bytes))
  const edgesHz = Array.from({ length: bars + 1 }, (_, i) => Math.round(40 * (400 ** (i / bars))))
  return Promise.resolve({ mediaId, state: 'ready', stepsPerSecond, firstStep, edgesHz, unitDb, levels })
}

function withDemoWaveforms(state: RoomState): RoomState {
  if (!state.editor || state.editor.waveforms) return state
  const rate = 48000
  const wrap = (choice: NonNullable<RoomState['editor']>['choices'][keyof NonNullable<RoomState['editor']>['choices']], aligned: boolean) => ({
    ...choice,
    durations: choice.durations.map(d => ({
      ...d,
      window: d.window ?? {
        outgoingStartSample: Math.max(0, Math.round((60 - d.seconds) * rate)),
        outgoingEndSample: 60 * rate,
        outgoingSpeed: 1,
        incomingStartSample: 0,
        incomingEndSample: Math.round(d.seconds * rate),
        incomingSpeed: 1,
        durationSeconds: d.seconds,
        ...(aligned && d.beats >= 4 && d.beats % 4 === 0 ? { bars: d.beats / 4 } : {}),
      },
    })),
  })
  return {
    ...state,
    editor: {
      ...state.editor,
      waveforms: {
        sampleRate: rate,
        outgoing: { mediaId: 'demo-out', minSample: 0, maxSample: 80 * rate, speed: 1 },
        incoming: { mediaId: 'demo-in', minSample: 0, maxSample: 80 * rate, speed: 1 },
      },
      choices: {
        crossfade: wrap(state.editor.choices.crossfade, true),
        bassSwap: wrap(state.editor.choices.bassSwap, true),
        fade: wrap(state.editor.choices.fade, false),
        cut: state.editor.choices.cut,
      },
    },
  }
}

type Scene = keyof typeof scenes
type ChatScene = keyof typeof chatScenes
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
  if (action.type === 'requeueSong') {
    const song = state.played!.find(s => s.id === action.songId)!
    const place = action.afterId === undefined ? queue.length : queue.findIndex(s => s.id === action.afterId) + 1
    const back = { ...song, id: song.id + '-', replacesId: song.id, ready: true }
    return { ...done([...queue.slice(0, place), back, ...queue.slice(place)]), played: state.played!.filter(s => s !== song) }
  }
  if (action.type === 'removeSong')
    return done(queue.filter(s => s.id !== action.songId),
      `${queue.find(s => s.id === action.songId)?.name} saiu da fila. O arquivo continua no computador.`)
  if (action.type === 'applyTransition') {
    const { type, beats } = action.transition
    const seconds = choices[type].durations.find(d => d.beats === beats)?.seconds ?? 0
    const bridgeId = editor?.mashup?.bridgeId
    const nextQueue = bridgeId ? queue.filter(s => s.id !== bridgeId) : queue
    return done(nextQueue.map(s => s.id === action.songId ? { ...s, transition: { type, beats, seconds }, transitionBlocked: undefined } : s),
      `Transição mudada para ${longTransition({ type, beats, seconds })}.`)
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
    case 'setOutputVolume': return { output: { volumeDb: action.volumeDb, muted: action.muted } }
    case 'dismissNotice': return { notices: notices.filter(n => n.id !== action.noticeId) }
    case 'answerProjectOffer': return { project: state.project && { ...state.project, offer: undefined } }
    case 'cancelTransition': return { editor: undefined }
    case 'editTransition': {
      const place = queue.findIndex(s => s.id === action.songId)
      const bridge = queue[place - 1]?.bridge ? queue[place - 1] : undefined
      const { transition } = queue[place]
      const fromSong = bridge ? queue[place - 2] ?? playback?.song : queue[place - 1] ?? playback?.song
      const active = transition ?? { type: 'crossfade' as const, beats: 16, seconds: 8 }
      return (transition || bridge) && { editor: { songId: action.songId, from: fromSong?.name ?? '', transition: active,
        choices, orderWaits: true, suggestion: bridge || active.type === 'bassSwap' ? undefined : offered,
        mashup: fromSong ? { voiceId: fromSong.id, ...bridge ? { bridgeId: bridge.id } : { reason: 'Mesmo ritmo e tom.' } } : undefined } }
    }
    case 'setOrderWaits': return { editor: editor && { ...editor, orderWaits: action.on } }
    case 'setShuffle': return { shuffle: action.on || undefined, automaticOrder: !action.on || undefined }
    case 'chooseMashup': return { mashup: scenes.mashup.state.mashup, notices: [] }
    case 'makeMashup': {
      const name = (id: string) => songsOf(state).find(song => song.id === id)!.name
      return { editor: undefined, mashup: { ...scenes.separating.state.mashup, voice: name(action.voiceId), base: name(action.baseId) } }
    }
    case 'cancelMashup': return { mashup: undefined, notices: state.mashup?.kind === 'making'
      ? [{ id: 'mashup', tone: 'info', text: 'Separação cancelada', actions: ['retry', 'dismiss'] }] : [] }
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

function answer(demo: Demo, action: RoomAction | { type: 'open', state: RoomState }): Demo {
  const { state, past, future } = demo
  const { playback } = state
  if (action.type === 'open') return { state: action.state, past: [], future: [] }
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
/** The scenes of the chat are over the Sala that plays, or over the one in `&sala=many`. Their names start with `chat-`. */
const room = Object.hasOwn(scenes, search.get('sala') ?? '') ? search.get('sala') as Scene : 'playing'
const chatOf = (id: string) => id.startsWith('chat-') && Object.hasOwn(chatScenes, id.slice(5))
  ? chatScenes[id.slice(5) as ChatScene].chat as ChatState : undefined
const roomOf = (id: string) => scenes[Object.hasOwn(scenes, id) ? id as Scene : room].state as RoomState
const first = search.get('cena') ?? 'playing'
const all = [...Object.entries(scenes), ...Object.entries(chatScenes).map(([id, scene]) => ['chat-' + id, scene] as const)]

function Gallery() {
  const [scene, setScene] = useState(first)
  const [last, setLast] = useState('')
  const [asking, setAsking] = useState(first === 'closing')
  const [{ state }, send] = useReducer(answer, { state: roomOf(first), past: [], future: [] })
  const [chat, setChat] = useState(chatOf(first))
  useEffect(() => {
    if (!search.has('abrir')) return
    const timer = setTimeout(() => {
      const btn = document.querySelector<HTMLElement>('.bridge-icon, .bridge-pill')
      if (btn?.getAttribute('aria-expanded') === 'false') btn.click()
    }, 50)
    return () => clearTimeout(timer)
  }, [scene])
  const act = useCallback((action: RoomAction) => {
    setLast(JSON.stringify(action))
    send(action)
  }, [])
  const talk = useCallback(async (action: ChatOperation) => {
    setLast(JSON.stringify(action))
    setChat(chat => chat && answerChat(chat, action))
    if (action.kind === 'send' || action.kind === 'sendAgain')
      setTimeout(() => setChat(chat => chat && answerChat(chat, { kind: 'finish' })), 3000)
    return true
  }, [])
  return <>
    <nav className="scenes">
      <label>Cena <select value={scene} onChange={({ target: { value: next } }) => {
        setScene(next)
        setAsking(next === 'closing')
        send({ type: 'open', state: roomOf(next) })
        setChat(chatOf(next))
        history.replaceState(null, '', '?cena=' + next)
      }}>{all.map(([id, { title }]) => <option key={id} value={id}>{title}</option>)}</select></label>
      {scene === 'closing' && <Button variant="outline" onClick={() => setAsking(true)}>Fechar o app</Button>}
      <span>Sem áudio. Último pedido: <output>{last || 'nenhum'}</output></span>
    </nav>
    <ChatDock key={scene} chat={chat} act={talk} room={state} opened><Room state={withDemoWaveforms(state)} act={act} readSpectrum={demoSpectrum} /></ChatDock>
    <SaveQuestion open={asking} onAnswer={answer => {
      setLast(answer)
      setAsking(false)
    }} />
    <RecoveryQuestion project={state.project} act={act} />
    <VersionQuestion project={state.project} act={act} />
  </>
}

const root = document.getElementById('root')!
if (search.has('testar')) void testScreen(undefined, search.get('testar') as ScreenPart || undefined).then(wrong => { root.innerText = wrong.join('\n') || 'Tudo certo.' })
else createRoot(root).render(<StrictMode><Gallery /></StrictMode>)
