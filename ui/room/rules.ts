// What the keys do and what is said aloud, apart from the components so it can be tested without a browser.
import type { QueuedSong, RoomAction, RoomState, Suggestion, Transition, TransitionType } from './state'

export type Key = { key: string, shiftKey?: boolean, ctrlKey?: boolean, altKey?: boolean, metaKey?: boolean, repeat?: boolean }

/** A song being moved and the song it would come after. Without `afterId`, it would be the first. */
export type Move = { songId: string, afterId?: string }
/** Without `move`, the move is over. `say` is read aloud. */
export type MoveStep = { move?: Move, action?: RoomAction, say: string }

/** Keys that work anywhere on the screen. `onControl` is true when the focus is on a button or field. */
export function screenKey(_key: Key, _onControl: boolean, _state: RoomState): RoomAction | undefined {
  return undefined
}

export function moveKey(_key: Key, _move: Move, _queue: QueuedSong[]): MoveStep | undefined {
  return undefined
}

/**
 * Tab and Esc while something is being edited: a song being moved or a transition being changed.
 * `touched` turns true at the first change by hand, and from then on the suggestion is ignored.
 */
export function editKey(
  _key: Key, _edit?: { suggestion?: Suggestion, touched: boolean },
): RoomAction | 'cancel' | undefined {
  return undefined
}

/** The draft after choosing another type: the closest duration that fits. */
export function changeType(_editor: NonNullable<RoomState['editor']>, draft: Transition, _type: TransitionType): Transition {
  return draft
}

/** What the Apply button of the transition editor asks for. */
export function applyDraft(_editor: NonNullable<RoomState['editor']>, _draft: Transition): RoomAction {
  return { type: 'cancelTransition' }
}

/** What a screen reader says when the state changes. Empty when there is nothing worth saying. */
export function announcement(_before: RoomState, _after: RoomState): string {
  return ''
}
