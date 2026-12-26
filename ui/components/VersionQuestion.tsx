import type { RoomAction, RoomState } from '../room/state'

/**
 * Asks which version of a project to open: the automatic copy or the saved one. Esc is the same as Cancelar. The question
 * about what is not saved comes first. It does not ask yet (#241).
 */
export function VersionQuestion(_: { project: RoomState['project'], act: (action: RoomAction) => void }) {
  return null
}
