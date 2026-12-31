import { createClient, errorMessage, type Transport } from '../commands'
import type {
  ErrorCode, Request, Response, RoomOperation, RoomReading, RoomStatus, TransportStatus,
} from '../contract.generated'
import type { NoStemModel } from '../stemModel'
import { missingNotice, refusalId, seekWaits, songsOf } from './rules'
import { createRoomLevels } from './sound'
import { editorChanged, pairLeft } from './texts'
import type { MashupWork, Notice, Playback, RoomAction, RoomState } from './state'

type Sound = Pick<TransportStatus, 'sample' | 'sampleRate'>
/** What the person asked for, with the names that the two songs had then. Trying again asks for the same. */
type Pair = Omit<Extract<RoomAction, { type: 'makeMashup' }>, 'type'> & Record<'voice' | 'base', string>
/** A mashup that the person accepted, until the engine takes it. `work` is the download that it waits for. */
type Start = { stop: AbortController, work?: MashupWork }

/** The next value, made of the parts of the old one that say the same. Items with an id are found by it. */
function reuse<T>(old: unknown, next: T): T {
  if (old === next || typeof old !== 'object' || typeof next !== 'object' || !old || !next ||
      Array.isArray(old) !== Array.isArray(next)) return next
  const before = old as Record<string, unknown>
  const find = (key: string, value: unknown) => {
    const id = Array.isArray(old) && (value as { id?: string } | null)?.id
    return id ? (old as { id?: string }[]).find(item => item.id === id) : before[key]
  }
  const pairs = Object.entries(next).map(([key, value]) => [key, reuse(find(key, value), value)] as const)
  if (pairs.length === Object.keys(old).length && pairs.every(([key, value]) => before[key] === value)) return old as T
  return (Array.isArray(next) ? pairs.map(([, value]) => value) : Object.fromEntries(pairs)) as T
}

function place(
  { state, song, startSample, endSample, changeSample, sound: clip, mix, bridge }: NonNullable<RoomStatus['playback']>, sampleRate: number, sound?: Sound,
): Playback {
  const seconds = (from: number, to: number) => sound ? Math.max(0, to - from) / sound.sampleRate : 0
  const now = sound?.sample ?? 0
  const position = seconds(startSample, now)
  const rate = sound?.sampleRate || sampleRate
  const fileTime = rate ? clip.sourceOffsetSamples / rate + position * clip.speed : position
  const playback: Playback = { state, song, position, fileTime }
  if (sampleRate) {
    playback.length = (endSample - startSample) / sampleRate
    playback.change = (changeSample - startSample) / sampleRate
  }
  if (mix) {
    const total = seconds(mix.startSample, mix.endSample)
    const elapsed = Math.min(total, seconds(mix.startSample, now))
    const mixFileTime = rate && mix.sound
      ? mix.sound.sourceOffsetSamples / rate + seconds(mix.sound.startSample, now) * mix.sound.speed
      : elapsed
    playback.mix = {
      to: mix.to, transition: { type: mix.type, seconds: Math.round(total) },
      elapsed, total, fileTime: mixFileTime,
    }
  }
  if (bridge) playback.bridge = bridge
  return playback
}

function parse(text: string): RoomStatus {
  const status = JSON.parse(text)
  if (!status || !Number.isSafeInteger(status.revision) || !status.blocked ||
      !Array.isArray(status.queue) || !Array.isArray(status.notices))
    throw new Error('O motor enviou um estado inválido da Sala.')
  return status
}

/** What the screen can ask today. The other actions belong to parts that it still hides. */
function toRequest(action: RoomAction, editorId?: string): Request | undefined {
  // The project keeps this one, not the Sala.
  if (action.type === 'dismissNotice' && action.noticeId === missingNotice) return { op: 'dismissMissingSongs' }
  switch (action.type) {
    case 'undo': case 'redo': case 'newProject': case 'openProject': case 'saveProject': case 'saveProjectAs':
      return { op: action.type }
    case 'applyTransition':
      return editorId === undefined ? undefined
        : { op: 'room', action: { kind: action.type, editorId, transition: action.transition } }
    case 'answerSaveQuestion': return { op: action.type, answer: action.answer }
    case 'answerProjectOffer': return { op: action.type, id: action.id, answer: action.answer }
    case 'play': case 'pause': case 'next': case 'previous': case 'playSong': case 'addSongs': case 'addFolder': case 'addDragged':
    case 'moveSong': case 'requeueSong': case 'removeSong': case 'retryNotice': case 'dismissNotice':
    case 'acceptSuggestion': case 'dismissSuggestion': case 'setSuggestions':
    case 'editTransition': case 'cancelTransition': case 'setOrderWaits': case 'setShuffle':
    case 'chooseMashup': case 'makeMashup': case 'cancelMashup': case 'editSongInfo': {
      const { type, ...rest } = action
      return { op: 'room', action: { kind: type, ...rest } as unknown as RoomOperation }
    }
  }
}

/**
 * Runs before a mashup starts and ends when songs can be separated, or with why they cannot, ready to show. It is where
 * #483 asks about the model and waits for its download: `show` puts it on the screen, and `stop` tells that the person
 * cancelled it.
 */
export type BeforeSeparating =
  (show: (download: { bytes: number, progress: number }) => void, stop: AbortSignal) => Promise<NoStemModel | undefined>

/**
 * Joins the Sala screen to the engine. `subscribe` and `state` are the two halves of useSyncExternalStore, and `act`
 * is always the same function. The state is missing until the engine answers for the first time.
 * Without `beforeSeparating`, a mashup starts at once.
 */
export function createRoom(transport: Transport, beforeSeparating?: BeforeSeparating) {
  const client = createClient(transport)
  const songLevels = createRoomLevels(client)
  let active = false, reading = false, polling = false
  let status: RoomStatus | undefined
  let sound: Sound | undefined
  let sampleRate = 0
  /** Counts the jumps, because a reading from before one of them tells an old position. */
  let jumps = 0
  let state: RoomState | undefined
  let notify = () => {}
  let timer: ReturnType<typeof setTimeout> | undefined
  /** Why the last action was refused, or why there is no state to show. */
  let refusal: Notice | undefined
  let refusals = 0
  /** Drags without an answer. A second one may come while the songs of the first are still being found. */
  let drags = 0
  /** The volume that the person chose last, until the engine answers about it. A drag chooses many. */
  let volume: RoomState['output']
  let sendingVolume = false
  /** The suggestion or the editor that the person answered, until the engine does. A second answer would be refused for nothing. */
  let answering: string | undefined
  let starting: Start | undefined
  /** The mashup of the notice that offers to try again. */
  let failed: Pair | undefined

  function draw() {
    if (!active || !status && !refusal) return
    const {
      project, blocked, playback, played, queue, notices, automaticOrder, shuffle, suggestionsOn, suggestion, editor, mashup, output,
    }: Omit<RoomStatus, 'revision'> = status ?? { blocked: {}, queue: [], notices: [] }
    const next: RoomState = { blocked, queue, notices: refusal ? [...notices, refusal] : notices }
    if (project) next.project = project
    if (playback) next.playback = place(playback, sampleRate, sound)
    if (played) next.played = played
    if (automaticOrder) next.automaticOrder = true
    if (shuffle) next.shuffle = true
    if (suggestionsOn !== undefined) next.suggestionsOn = suggestionsOn
    if (suggestion) next.suggestion = suggestion
    if (editor) next.editor = editor
    if (starting?.work ?? mashup) next.mashup = starting?.work ?? mashup
    if (output) next.output = volume ?? output
    if (drags) next.dropping = true
    const last = state
    state = reuse(state, next)
    if (state !== last) notify()
  }

  function receive(next?: RoomStatus) {
    if (!next) return
    // Whatever refused the reading before works now.
    if (refusal?.id === 'reading') refusal = undefined
    // The answer to an action and the event may come in any order.
    if (!status || next.revision > status.revision) {
      const prev = status?.playback, cur = next.playback
      // Back to an earlier song, switching to another song/project, or stopping: until the next transport reading,
      // the old sample would belong to another song or position.
      const back = (cur?.startSample ?? 0) < (prev?.startSample ?? 0)
      const switched = !!prev && (!cur || (cur.song.id !== prev.song.id && cur.song.id !== prev.mix?.to.id) ||
        (cur.song.id === prev.song.id && cur.sound.mediaId !== prev.sound.mediaId))
      if (back || switched || cur?.state === 'stopped' && prev?.state !== 'stopped') {
        sound = undefined
        ++jumps
      }
      status = reuse(status, next)
      songLevels.sync(status.playback, sampleRate)
      follow()
    } else {
      // A page that was hidden lost the events of the reading, and the state only gets another number when more changes.
      const { revision, queue } = next
      for (const { id, reading } of queue)
        if (reading?.progress !== undefined) advance({ revision, songId: id, progress: reading.progress })
    }
    draw()
  }

  /**
   * The ring of the song being read. It tells of one state only, and with any other the next one comes soon. It never
   * goes back, because an answer may come after an event that left later.
   */
  function advance({ revision, songId, progress }: RoomReading) {
    if (status?.revision !== revision) return
    const queue = status.queue.map(song => song.id === songId && song.reading ?
      { ...song, reading: { progress: Math.max(progress, song.reading.progress ?? 0) } } : song)
    status = { ...status, queue }
    draw()
  }

  function hear(response: Response) {
    if (!response.ok || !response.transport) return
    sound = response.transport
    sampleRate = sound.sampleRate
  }

  const visible = () => document.visibilityState === 'visible'
  function follow(ms = 0) {
    clearTimeout(timer)
    if (active && visible() && status?.playback) timer = setTimeout(poll, ms)
  }
  async function poll() {
    if (polling) return
    polling = true
    const asked = status, jump = jumps
    try {
      const response = await client.readTransport()
      if (jump === jumps) hear(response)
      draw()
    } catch { /* The next reading may work. */ }
    polling = false
    // While the sound stands still one reading is enough, but it must start after the pause or the jump.
    if (status?.playback?.state === 'playing') follow(50)
    else if (asked !== status || jump !== jumps) follow()
  }

  /** Shows a notice that is of this page and not of the engine. */
  function tell(notice: Omit<Notice, 'id'>, id = refusalId + ++refusals) {
    refusal = { id, ...notice }
    draw()
  }
  const refuse = (code: ErrorCode, message = errorMessage(code), id?: string) =>
    tell({ tone: 'warning', text: message, actions: ['dismiss'] }, id)

  async function read() {
    if (reading) return
    reading = true
    try {
      const response = await client.readRoom()
      if (response.ok) receive(response.room)
      else refuse(response.error.code, response.error.message, 'reading')
    } catch { refuse('InternalError', undefined, 'reading') }
    reading = false
  }

  /** Goes to a point of the song that plays. The bar stays there while the engine does not answer. */
  async function seek({ songId, seconds }: Extract<RoomAction, { type: 'seek' }>) {
    if (!sampleRate || !status?.playback || status.playback.song.id !== songId || seekWaits(status)) return
    const sample = status.playback.startSample + Math.round(seconds * sampleRate)
    const jump = ++jumps
    sound = { sample, sampleRate }
    refusal = undefined
    draw()
    let response: Response | undefined
    try { response = await client.ask({ op: 'seek', sample }) } catch { /* Told below. */ }
    if (!response?.ok) {
      refuse(response?.error.code ?? 'InternalError')
      // The sound is still where it was.
      return follow()
    }
    if (jump === jumps) hear(response)
    draw()
  }

  /** One request at a time: the places that a drag passes by while the engine answers are never sent. */
  async function setVolume({ volumeDb, muted }: Extract<RoomAction, { type: 'setOutputVolume' }>) {
    volume = { volumeDb, muted }
    refusal = undefined
    draw()
    if (sendingVolume) return
    sendingVolume = true
    while (volume) {
      const asked: RoomState['output'] = volume
      let response: Response | undefined
      try { response = await client.ask({ op: 'setOutputVolume', ...asked }) } catch { /* Told below. */ }
      if (response?.ok) receive(response.room)
      if (volume !== asked) continue
      volume = undefined
      if (response?.ok) draw()
      else refuse(response?.error.code ?? 'InternalError', response?.error.message)
    }
    sendingVolume = false
  }

  const nameOf = (id: string) => status && songsOf(status).find(song => song.id === id)?.name

  /** Asks the engine for a mashup, once songs can be separated. */
  async function makeMashup(pair: Pair) {
    // A second press asks for the same thing.
    if (starting) return
    const { voice, base, ...asked } = pair, { voiceId, baseId } = asked
    const mine: Start = starting = { stop: new AbortController() }
    let problem: NoStemModel | undefined
    try {
      problem = await beforeSeparating?.(download => {
        const isFirst = !mine.work
        mine.work = { kind: 'making', voice, base, step: 'downloading', ...download }
        // Not before, so the focus goes from the button that tried again to the work.
        if (isFirst) refusal = undefined
        draw()
        // The queue is back while the person waits, so the choice or editor is over.
        if (isFirst && status?.mashup) void ask({ type: 'cancelMashup' })
        if (isFirst && status?.editor) void ask({ type: 'cancelTransition' })
      }, mine.stop.signal)
    } catch { problem = { failed: errorMessage('InternalError') } }
    const left = !!mine.work && [voiceId, baseId].some(id => nameOf(id) === undefined)
    // The download stays on the screen until the engine shows its own work.
    if (!problem && !left && !mine.stop.signal.aborted) await ask({ type: 'makeMashup', ...asked })
    starting = undefined
    if (typeof problem === 'string') tell({ tone: 'info', text: problem, actions: ['dismiss'] })
    else if (problem) {
      failed = pair
      tell({ tone: 'error', text: problem.failed, actions: ['retry', 'dismiss'] })
    } else if (left) tell({ tone: 'warning', text: pairLeft, actions: ['dismiss'] })
    else draw()
  }

  async function act(action: RoomAction) {
    if (action.type === 'seek') return seek(action)
    if (action.type === 'setOutputVolume') return setVolume(action)
    if (action.type === 'dismissNotice' && action.noticeId === refusal?.id) {
      refusal = undefined
      draw()
      return
    }
    if (action.type === 'retryNotice' && action.noticeId === refusal?.id && failed) return makeMashup(failed)
    // With a single song, the engine only says that it takes two, and that needs no model.
    if (action.type === 'makeMashup' && action.voiceId !== action.baseId)
      return makeMashup({ ...action, voice: nameOf(action.voiceId) ?? '', base: nameOf(action.baseId) ?? '' })
    if (action.type === 'cancelMashup') starting?.stop.abort()
    return ask(action)
  }

  async function ask(action: RoomAction) {
    // What was chosen for one song never goes to the editor of another.
    const editorId = action.type === 'applyTransition' && status?.editor?.songId === action.songId ? status.editor.id : undefined
    if (action.type === 'applyTransition' && editorId === undefined) return refuse('InvalidTarget', editorChanged)
    const request = toRequest(action, editorId)
    if (!request) return
    const answer = action.type === 'acceptSuggestion' || action.type === 'dismissSuggestion' ? action.suggestionId : editorId
    if (answer !== undefined) {
      if (answer === answering) return
      answering = answer
    }
    const drag = Number(action.type === 'addDragged')
    drags += drag
    refusal = undefined
    draw()
    let response: Response | undefined
    try { response = await client.ask(request) } catch { /* Told below. */ }
    drags -= drag
    if (answer === answering) answering = undefined
    if (!response) refuse('InternalError')
    else if (!response.ok) {
      const { code, message } = response.error
      // Only these messages are ready to show. The others are for programmers.
      const ready = ['room', 'newProject', 'openProject', 'saveProject', 'saveProjectAs', 'answerSaveQuestion', 'answerProjectOffer',
        'dismissMissingSongs'].includes(request.op) || code === 'HistoryRefused'
      refuse(code, ready ? message : undefined)
    } else {
      // A jump that the engine chose. It may be inside the same song, with the sound paused, and then nothing in the new
      // state says that the position is another one.
      if (action.type === 'previous') ++jumps
      receive(response.room)
      if (action.type === 'previous') follow()
      draw()
    }
  }

  function subscribe(listener: () => void) {
    active = true
    notify = listener
    const stops = [
      transport.listen('roomChanged', text => {
        try { receive(parse(text)) } catch { void read() }
      }),
      transport.listen('roomReading', text => {
        try { advance(JSON.parse(text)) } catch { /* The next one may work. */ }
      }),
    ]
    const shown = () => {
      if (visible()) void read()
      follow()
    }
    document.addEventListener('visibilitychange', shown)
    void read()
    follow()
    return () => {
      active = false
      clearTimeout(timer)
      songLevels.clear()
      document.removeEventListener('visibilitychange', shown)
      stops.forEach(stop => stop())
    }
  }
  const levels = (songId: string) => songLevels.levels(status?.playback, sound?.sample, sampleRate, songId)
  const readSpectrum = async (mediaId: string, range: { startSample: number, endSample: number }) => {
    try {
      const response = await client.readSpectrum(mediaId, range)
      return response.ok ? response.spectrum : undefined
    } catch {
      return undefined
    }
  }
  return { subscribe, state: () => state, act: (action: RoomAction) => void act(action), levels, readSpectrum }
}
