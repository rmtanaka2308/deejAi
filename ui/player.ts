import type { Slot } from './arrangement'
import type { createClient } from './commands'
import type { Job, ProjectSnapshot, TransportStatus } from './contract.generated'

export type PlayerState = {
  project?: ProjectSnapshot
  transport?: TransportStatus
  imports: Partial<Record<Slot, Job>>
  error?: string
}

export function createPlayer(client: ReturnType<typeof createClient>) {
  const state: PlayerState = { imports: {} }
  return {
    subscribe: (notify: () => void) => () => {},
    snapshot: () => state,
    choose: async (slot: Slot) => {},
    cancel: async (slot: Slot) => {},
    control: async (action: 'play' | 'pause' | 'stop' | 'preview') => {},
  }
}
