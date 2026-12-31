// Everything the Sala screen needs to draw itself, and everything a person can do on it.
// The screen never talks to the engine: whoever mounts it fills RoomState and handles RoomAction.
// Texts called `reason`, `text` or `blocked` arrive ready to show, in plain Portuguese.
// The playback position changes many times per second. Keep the other objects identical between
// two states when they did not change, so a queue of 100 songs is not drawn again on each tick.

/** Same names as the transition records of ADR 0009. */
export type TransitionType = 'crossfade' | 'bassSwap' | 'fade' | 'cut'

/**
 * `beats` is what counts: how many beats of the current song both songs sound together. It is the
 * `lengthBeats` of ADR 0009: 2, 4 or 8 in a `fade`, and 8, 16 or 32 in a `crossfade` or `bassSwap`.
 * Songs that cannot be lined up only get a `crossfade` of 3 seconds, and its beats are seldom a whole number.
 * `seconds` is the whole passage, from the first change in the current song to the next one playing
 * alone. It is only for reading, already rounded by whoever fills it. In a `fade` the passage is longer
 * than the beats together: the usual 4 beats take about 3 seconds. A `cut` has 0 in both.
 */
export type TransitionWindow = {
  outgoingStartSample: number
  outgoingEndSample: number
  outgoingSpeed: number
  incomingStartSample: number
  incomingEndSample: number
  incomingSpeed: number
  durationSeconds: number
  /** Present only when the transition follows a 4-beat bar grid. */
  bars?: number
}

export type EditorSongWaveform = {
  mediaId: string
  minSample: number
  maxSample: number
  speed: number
}

export type EditorWaveforms = {
  sampleRate: number
  outgoing: EditorSongWaveform
  incoming: EditorSongWaveform
}

export type Duration = { beats: number, seconds: number, window?: TransitionWindow }
export type Transition = Duration & { type: TransitionType }

export type Song = {
  id: string
  /** Title, or the file name when the file has no title. */
  name: string
  artist?: string
  /** Missing while the file is still being read. */
  seconds?: number
  bpm?: number
}

/** The one going on, as part of `Playback`. Its beats are not on the screen, so they may be missing. */
export type CurrentTransition = Omit<Transition, 'beats'> & Partial<Pick<Transition, 'beats'>>

/** Present on a mashup while it joins its two neighboring songs in the queue, or plays between them. */
export type Bridge = { voice: string, base: string }

/** The id is of the place in the queue, so the same file can be there twice. */
export type QueuedSong = Song & {
  /** Read, analysed and prepared: it can play as soon as its turn comes. */
  ready: boolean
  /**
   * Its file is being read now. Missing while it waits for its turn, because the app reads one at a time.
   * `progress` goes from 0 to 1, and is missing when the file does not tell its length.
   */
  reading?: { progress?: number }
  /** The person chose this place, and the automatic order leaves it there. */
  fixed?: boolean
  /** How the song before leads into this one. Missing while the app has not chosen it yet. */
  transition?: Transition
  /** Why there will be no transition to choose. Without it and without `transition`, the app still prepares one. */
  transitionBlocked?: string
  /** Why this song cannot be moved, removed or have its transition changed right now. */
  blocked?: string
  /** Why this song cannot play right now. */
  playBlocked?: string
  /** The id that it had among the ones that played, when it went back to the queue. Nothing on the screen shows it. */
  replacesId?: string
  /** Present while this song is a mashup joining the song right before it to the one right after it. */
  bridge?: Bridge
}

export type PlayedSong = Song & {
  /** Why this song cannot go back to the queue right now. */
  blocked?: string
}

/** `cut` starts the other song at once, and `transition` plays both together from the next bar on. */
export type SongChange = 'cut' | 'transition'

export type Playback = {
  /** `stopped` means it has not started yet. */
  state: 'stopped' | 'playing' | 'paused'
  song: Song
  /** Seconds since the start of the song. */
  position: number
  /** Current position inside the source audio file, in seconds (accounting for clip offset and speed, for synced lyrics). */
  fileTime?: number
  /**
   * How many seconds of the song are heard, up to the end of the change to the next one. Files may end in silence, and
   * Próxima ends a song sooner. Missing until the engine tells the position, and then the bar takes the whole file.
   */
  length?: number
  /** Where the change to the next song starts, in seconds since the start of this one. Without a next one, its end. */
  change?: number
  /** Present from the start to the end of a transition. `song` is on its way out and `to` on its way in. */
  mix?: { to: Song, transition: CurrentTransition, elapsed: number, total: number, fileTime?: number }
  /** Present when the song playing now is a mashup joining the song before it to the next one. */
  bridge?: Bridge
}

export type Notice = {
  id: string
  tone: 'info' | 'success' | 'warning' | 'error'
  text: string
  /** Errors stay until the person acts, so they always offer `dismiss`. */
  actions?: ('undo' | 'retry' | 'dismiss')[]
}

/** The id lets the engine refuse a suggestion that no longer holds. */
export type Suggestion = { id: string, transition: Transition, reason: string }

/** What fits between this pair of songs. */
export type TransitionChoice = {
  /**
   * From the shortest to the longest. Transitions follow the blocks of the songs, so few lengths fit.
   * Empty for a `cut` and for a blocked type. Keep the current duration among the ones of its type:
   * without it the editor shows the closest one, and Apply asks for that change.
   */
  durations: Duration[]
  /** The beats of the duration this type starts with, one of `durations`. Missing only when they are empty. */
  usual?: number
  /** Why there is no longer or shorter one, shown beside the choice. */
  reason?: string
  /** Why this type cannot be used between these two songs. */
  blocked?: string
}

/** Two songs that fit in a mashup, and why. */
export type MashupPair = { voiceId: string, baseId: string, reason: string }

/** The app is making a mashup, which may take two minutes. Its end is a notice. */
export type MashupWork = { kind: 'making', voice: string, base: string } & (
  /** `progress` goes from 0 to 1 through the two steps. */
  | { step: 'separating' | 'building', progress: number }
  /** Only before the first one, while the model that separates the songs arrives (#483). `bytes` is the size of all of it. */
  | { step: 'downloading', progress: number, bytes: number })

/** A song with the voice of one song and the base of another, from the choice of the two until it is in the queue. */
export type Mashup =
  /** The person is choosing. A few pairs that fit, the ones to propose first in front, and none while no two songs fit. */
  /** `mashups` are the ids of the songs that are mashups already, which cannot be in another one. Missing when there are none. */
  | { kind: 'choosing', pairs: MashupPair[], mashups?: string[] }
  | MashupWork

/** What is missing here is missing on the screen too, so a part appears as soon as the engine has it. */
export type RoomState = {
  /**
   * Missing while projects cannot be saved or opened. Without a name, the project was never saved. `saving` lasts until
   * the files are on the disk. `asking` means that the project is about to go away, and the person has to say what to do
   * with what is not saved. `copyProblem` says that the automatic copies fail and what to do, and it goes away by itself.
   * `missing` has the names of the songs whose file was not found when the project opened, until the person dismisses the
   * notice, and `allMissing` means that they are all the songs of the project. `offer` means that the project to open has
   * an automatic copy newer than what was saved, and the person has to choose. Its times are in ISO 8601 and UTC.
   */
  project?: {
    name?: string, unsaved: boolean, saving?: boolean, asking?: boolean, copyProblem?: string
    missing?: string[], allMissing?: boolean
    offer?:
      | { id: string, kind: 'version', name: string, copiedAt: string, savedAt: string }
      | { id: string, kind: 'recovery', songCount: number, copiedAt: string }
  }
  /** Why each action cannot happen now. A missing key means it can. */
  blocked: { play?: string, next?: string, undo?: string, redo?: string }
  /** The song that is playing, or that plays first. Missing while no song is ready. */
  playback?: Playback
  /** The songs that already played, from the first to the last one heard. Missing while there are none. */
  played?: PlayedSong[]
  /** What comes after `playback.song`, or after `playback.mix.to` during a transition, in order. */
  queue: QueuedSong[]
  notices: Notice[]
  /** Missing while there are no suggestions, on or off. */
  suggestionsOn?: boolean
  /** The app chooses the order of the queue. */
  automaticOrder?: boolean
  /** The songs to come are in a drawn order, and each new one takes a drawn place. Never together with `automaticOrder`. */
  shuffle?: boolean
  /**
   * How loud the person hears the app, from -120 (silence) to 0 dB. It belongs to this computer, not to the project.
   * Muted keeps the volume to come back to. Missing while the app cannot change it.
   */
  output?: { volumeDb: number, muted: boolean }
  /** Files are being dragged over the page. It stays until they are dropped or leave, also outside the page's sight. */
  dropping?: boolean
  /** The next song the app proposes. It disappears as soon as it no longer holds. */
  suggestion?: Suggestion & { song: Song }
  /**
   * The transition being changed, after `editTransition`. `songId` is the queued song it leads to.
   * It goes away with `applyTransition`, `cancelTransition` or when its suggestion is accepted.
   */
  editor?: {
    /** Of this opening. The scenes have none. */
    id?: string
    songId: string
    from: string
    transition: Transition
    choices: Record<TransitionType, TransitionChoice>
    suggestion?: Suggestion
    /** Whether a mashup can join these two songs, or already does. */
    mashup?: { voiceId: string, bridgeId?: string, reason?: string, blocked?: string }
    /** Media ids and sample bounds for reading real waveforms via `readSpectrum`. */
    waveforms?: EditorWaveforms
    /** The automatic order waits for the edit. It belongs to this computer, like the volume. */
    orderWaits?: boolean
  }
  /** After `chooseMashup`. It goes away with `cancelMashup` or when the new song is in the queue. */
  mashup?: Mashup
}

export type RoomAction =
  | { type: 'newProject' | 'openProject' | 'saveProject' | 'saveProjectAs' }
  | { type: 'answerSaveQuestion', answer: 'save' | 'discard' | 'cancel' }
  /** Which version of the project to open, or what to do with a recoverable mix. The id is the one of `project.offer`. */
  | { type: 'answerProjectOffer', id: string, answer: 'copy' | 'saved' | 'cancel' | 'recover' | 'delete' | 'later' }
  | { type: 'undo' | 'redo' | 'play' | 'pause' }
  | { type: 'next', change: SongChange }
  /** Back to the start of this song, or to the one before it. The engine chooses, because only it knows the exact moment. */
  | { type: 'previous' }
  /** Any song of the queue. It goes to the front, and the ones that were before it come right after. */
  | { type: 'playSong', songId: string, change: SongChange }
  /** Goes to a point of the song that plays. Another one may have started since the person pressed the bar. */
  | { type: 'seek', songId: string, seconds: number }
  | { type: 'setOutputVolume', volumeDb: number, muted: boolean }
  | { type: 'addSongs' | 'addFolder' }
  /** Files dragged from outside came in. Whoever handles it receives them, because the page cannot see their paths. */
  | { type: 'addDragged' }
  /** `afterId` is the song that will be right before it. Without it, the song becomes the first. */
  | { type: 'moveSong', songId: string, afterId?: string }
  /** A song of `played` goes back to the queue. Without `afterId`, the app chooses the place. */
  | { type: 'requeueSong', songId: string, afterId?: string }
  | { type: 'removeSong', songId: string }
  /** Updates display title and artist of a song inside deejAi. Empty title falls back to the file name. */
  | { type: 'editSongInfo', songId: string, title: string, artist: string }
  | { type: 'editTransition', songId: string }
  | { type: 'cancelTransition' }
  /** Type and duration together, as one edit. */
  | { type: 'applyTransition', songId: string, transition: Pick<Transition, 'type' | 'beats'> }
  | { type: 'setOrderWaits', on: boolean }
  | { type: 'setShuffle', on: boolean }
  /** `cancelMashup` closes the choice or stops the work. */
  | { type: 'chooseMashup' | 'cancelMashup' }
  /**
   * Any two songs on the screen: of the queue, playing or already played. The mashup ends at `voiceEndSeconds` of the
   * file of the voice, or before. Without it, the app chooses. `short` asks for about 20 seconds.
   */
  | { type: 'makeMashup', voiceId: string, baseId: string, voiceEndSeconds?: number, short?: boolean }
  | { type: 'acceptSuggestion' | 'dismissSuggestion', suggestionId: string }
  | { type: 'setSuggestions', on: boolean }
  | { type: 'retryNotice' | 'dismissNotice', noticeId: string }
