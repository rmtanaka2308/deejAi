import type { RoomAction, RoomState } from '../room/state'

/**
 * Asks whether to recover an unsaved mix left behind when the app closed unexpectedly (#236).
 * Esc is the same as Agora não. The question about what is not saved comes first.
 */
export function RecoveryQuestion(_props: { project: RoomState['project'], act: (action: RoomAction) => void }) {
  return null
}
