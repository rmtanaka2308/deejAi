// Where the chat fits in the window, and how big it can be there (docs/design/configuracoes.md). In px of the page.
import type { ChatLayout } from '../contract.generated'

export type ChatPlace = ChatLayout['place']
export type Area = { width: number, height: number }

const usual = { bottom: 300, side: 400 }
export const least = { bottom: 190, side: 340 }
/** What is left to the Sala: its header and the player under each other, or the width of its smallest drawing. */
const sala = { bottom: 280, side: 560 }

export const most = (place: ChatPlace, { width, height }: Area) =>
  Math.max(least[place], (place === 'side' ? width : height) - sala[place])
export const fitsBeside = ({ width }: Area) => width >= least.side + sala.side
/** The size that is drawn. What the person chose stays as it is, for when the window grows again. */
export const sizeIn = (place: ChatPlace, area: Area, chosen = usual[place]) =>
  Math.round(Math.max(least[place], Math.min(most(place, area), chosen)))
