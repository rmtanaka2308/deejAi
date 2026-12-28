// Every suggestion says whether it is a transition or a mashup (#539). That it fits in 360 px needs a real page:
// testKinds in selfTest/testSuggestion.tsx.
import { expect, it } from 'vitest'
import { announcement } from './rules'
import { scenes } from './scenes'
import { show } from './testing'

const { playing, editing, mashup } = scenes
/** What each card starts with. The drawing is hidden from who hears the screen, and the word is not. */
const starts = (html: string, card: RegExp) => html.split(card).slice(1).map(inside =>
  /^(?:<div class="grow(?: name)?">)?<small class="suggested"><svg[^>]*class="[^"]*?(lucide-[\w-]+)[^"]*"[^>]*aria-hidden="true"[^]*?<\/svg>([^<]+)<\/small>/
    .exec(inside)?.slice(1))

it.each([
  ['the next song', playing.state, /<div class="row ghost"[^>]*>/, 1, ['lucide-move-right', 'Transição']],
  ['the editor', editing.state, /<div class="offer"[^>]*>/, 1, ['lucide-move-right', 'Transição']],
  ['the pairs of a mashup', mashup.state, /<li(?: class="chosen")?>(?=<div class="grow">)/, 4, ['lucide-layers', 'Mashup']],
] as const)('starts the card with an icon and the kind: %s', (_, state, card, count, kind) => {
  expect(starts(show(state).html, card)).toEqual(Array(count).fill(kind))
})

it('says the kind to who hears the screen', () => {
  const { suggestion: _, ...calm } = playing.state
  expect(announcement(calm, playing.state)).toContain('Transição: Troca de graves · 16 segundos.')
  expect(announcement(calm, editing.state)).toContain('Sugestão de transição: Troca de graves · 16 segundos.')
  for (const { state } of [playing, editing]) expect(show(state).html).toContain('role="group" aria-label="Sugestão de transição"')
})
