import { megabytes } from '../stemModel'
import type { CurrentTransition, MashupWork, RoomState, TransitionType } from './state'

/** `name` stands alone. `short` goes after the word "Transição" in the queue. In the order of the editor. */
export const transitions: Record<TransitionType, { name: string, short: string, help: string }> = {
  crossfade: {
    name: 'Troca suave', short: 'suave', help: 'Uma música baixa enquanto a outra aumenta.',
  },
  bassSwap: {
    name: 'Troca de graves', short: 'graves', help: 'A parte grave de uma música dá lugar à da outra.',
  },
  fade: {
    name: 'Subida', short: 'subida',
    help: 'A música atual some enquanto a próxima vem subindo. O grave da próxima só entra no fim.',
  },
  cut: {
    name: 'Corte seco', short: 'corte seco', help: 'Uma música para e a outra começa na hora, sem misturar.',
  },
}

/** For the tip of a type, which is only a picture: its name and what it does, or why it cannot be chosen. */
export function typeTip(type: TransitionType, blocked?: string) {
  const { name, help } = transitions[type]
  return blocked ? `${name} não está disponível. ${blocked}` : `${name}: ${help[0].toLowerCase()}${help.slice(1)}`
}

export const mashupChoice = {
  name: 'Mashup',
  short: 'mashup',
  help: 'Voz da música atual sobre a base da próxima.',
}

export function mashupTip(mashup: NonNullable<NonNullable<RoomState['editor']>['mashup']>) {
  if (mashup.blocked) return `Mashup não está disponível. ${mashup.blocked}`
  const base = `Mashup: ${mashupChoice.help[0].toLowerCase()}${mashupChoice.help.slice(1)}`
  return mashup.reason && !mashup.bridgeId ? `${base} ${mashup.reason}` : base
}

export const suggestionsOff = 'Sugestões desligadas. A fila continua em ordem automática.'
export const suggestionsOffInShuffle = 'Sugestões desligadas.'

/** The same words of the engine (room/Room.cpp), for when the editor of that song is already gone. */
export const editorChanged = 'A fila mudou enquanto você escolhia. Abra a transição de novo.'

/** The button of the editor that makes the automatic order wait. The name is the same on and off. */
export const orderWaits = {
  name: 'Fila espera a edição',
  on: 'A fila espera você terminar',
  off: 'A fila continua se arrumando. Se separar as duas músicas, a edição fecha.',
}

export const mashupOf = (voice: string, base: string) => `Voz de ${voice} com a base de ${base}`

/** What goes on while a mashup is made. */
export function mashupStep(work: MashupWork) {
  if (work.step === 'downloading') return `Baixando o modelo · ${megabytes(work.bytes)}`
  return { separating: 'Separando as músicas', building: 'Montando o mashup' }[work.step]
}

/** Why another mashup cannot start meanwhile. */
export const mashupWaits = ({ step }: MashupWork) =>
  `Espere ${step === 'downloading' ? 'o download' : 'a separação'} terminar ou cancele para escolher outro par.`

/** The two songs may leave while the model arrives, alone or with the whole project. */
export const pairLeft = 'O modelo está pronto, mas o par escolhido não está mais na Sala. Escolha outro.'

export const seconds = (count: number) => count + (count === 1 ? ' segundo' : ' segundos')

/** A time in words, for who hears the screen. */
export function longTime(total: number) {
  const minutes = Math.floor(total / 60), rest = Math.floor(total % 60)
  const words = minutes ? [minutes + (minutes === 1 ? ' minuto' : ' minutos')] : []
  return [...words, ...rest || !minutes ? [seconds(rest)] : []].join(' e ')
}

export function longTransition(transition: CurrentTransition) {
  const { name } = transitions[transition.type]
  return transition.seconds ? name + ' · ' + seconds(transition.seconds) : name
}

export function shortTransition(transition: CurrentTransition) {
  const { short } = transitions[transition.type]
  return transition.seconds ? short + ' · ' + transition.seconds + ' s' : short
}

export function clock(total: number) {
  const whole = Math.floor(total)
  return [whole / 60, whole % 60].map(part => String(Math.floor(part)).padStart(2, '0')).join(':')
}
