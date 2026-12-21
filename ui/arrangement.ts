import type { Command, ProjectSnapshot } from './contract.generated'

export type Slot = 'first' | 'second'

export function arrange(project: ProjectSnapshot, slot: Slot, mediaId: string, newId: () => string): Command[] {
  return []
}
