import type { Transport } from '../commands'
import type { RoomAction, RoomState } from './state'

/**
 * Joins the Sala screen to the engine. `subscribe` and `state` are the two halves of useSyncExternalStore, and `act`
 * is always the same function. The state is missing until the engine answers for the first time.
 */
export function createRoom(_transport: Transport) {
  // Only enough to compile the acceptance tests. The code comes after they are approved.
  return {
    subscribe: (_notify: () => void) => () => {},
    state: (): RoomState | undefined => undefined,
    act(_action: RoomAction) {},
  }
}
