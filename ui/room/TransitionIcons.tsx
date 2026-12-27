import { createLucideIcon, type LucideIcon } from 'lucide-react'
import type { TransitionType } from './state'

type Shape = [tag: 'path', attributes: Record<string, string>]
const line = (d: string): Shape => ['path', { d, key: d }]
const solid = (d: string): Shape => ['path', { d, key: d, fill: 'currentColor' }]

/** What each transition does with the sound, from left to right. Outlined is the song that leaves, filled the one that enters. */
export const transitionIcons: Record<TransitionType, LucideIcon> = {
  // One goes down while the other goes up.
  crossfade: createLucideIcon('crossfade', [line('M2 5c10 0 10 14 20 14'), line('M2 19c10 0 10-14 20-14')]),
  // Above, the songs go on. Below, only the bass changes hands.
  bassSwap: createLucideIcon('bass-swap', [line('M2 6c2.5-4 4.5-4 6.7 0s4.2 4 6.6 0 4.2-4 6.7 0'), line('M3 14h7v7H3z'), solid('M14 14h7v7h-7z')]),
  // A ramp.
  fade: createLucideIcon('rise', [line('M2 4c3 0 5 2 6 5'), solid('M4 20h17V5z')]),
  // One ends where the other starts.
  cut: createLucideIcon('cut', [line('M3 6h5v12H3z'), line('M12 2v20'), solid('M16 6h5v12h-5z')]),
}
