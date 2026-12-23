import type { Transition, TransitionType } from './state'

/** `name` stands alone. `short` goes after the word "Transição" in the queue. */
export const transitions: Record<TransitionType, { name: string, short: string }> = {
  crossfade: { name: 'Troca suave', short: 'suave' },
  bassSwap: { name: 'Troca de graves', short: 'graves' },
  fade: { name: 'Uma de cada vez', short: 'uma de cada vez' },
  cut: { name: 'Corte seco', short: 'corte seco' },
}

export const seconds = (count: number) => count + (count === 1 ? ' segundo' : ' segundos')

export function longTransition(transition: Transition) {
  const { name } = transitions[transition.type]
  return transition.seconds ? name + ' · ' + seconds(transition.seconds) : name
}

export function shortTransition(transition: Transition) {
  const { short } = transitions[transition.type]
  return transition.seconds ? short + ' · ' + transition.seconds + ' s' : short
}

export function clock(total: number) {
  const whole = Math.floor(total)
  return [whole / 60, whole % 60].map(part => String(Math.floor(part)).padStart(2, '0')).join(':')
}
