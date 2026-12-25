import { expect, it } from 'vitest'
import { scenes } from '../room/scenes'
import { isThere, mention, options, pieces, remove, rewrite, search, searched, type Draft, type Mention } from './draft'

const pulso: Mention = { kind: 'song', id: 'pulso', name: 'Pulso' }
const brisa: Mention = { kind: 'song', id: 'brisa', name: 'Brisa' }
/** "Troca @Pulso por @Brisa já" */
const draft: Draft = { text: 'Troca @Pulso por @Brisa já', mentions: [{ at: 6, piece: pulso }, { at: 17, piece: brisa }] }
const linked = ({ text, mentions }: Draft) => mentions.map(({ at, piece }) => text.slice(at, at + piece.name.length + 1))

it.each([
  ['typing before both', 'Oi, Troca @Pulso por @Brisa já', 4, ['@Pulso', '@Brisa']],
  ['an @ right before a name', 'Troca @@Pulso por @Brisa já', 7, ['@Pulso', '@Brisa']],
  ['typing right after a name', 'Troca @Pulsoo por @Brisa já', 13, ['@Pulso', '@Brisa']],
  ['typing inside a name', 'Troca @Puulso por @Brisa já', 9, ['@Brisa']],
  ['erasing the end of a name', 'Troca @Puls por @Brisa já', 11, ['@Brisa']],
  ['erasing from one name to the other', 'Troca isa já', 6, []],
  ['pasting over everything', '@Pulso @Brisa', 13, []],
])('%s', (_, text, cursor, left) => {
  expect(linked(rewrite(draft, text, cursor))).toEqual(left)
})

it('puts a name in the place of the search, also between two others', () => {
  const typed = rewrite(draft, 'Troca @Pulso @br por @Brisa já', 16)
  const found = searched(typed, 16)!
  expect(found).toEqual({ at: 13, words: 'br' })
  const { draft: next, cursor } = mention(typed, found, brisa)
  expect(next.text).toBe('Troca @Pulso @Brisa por @Brisa já')
  expect(linked(next)).toEqual(['@Pulso', '@Brisa', '@Brisa'])
  expect(cursor).toBe(20)
  expect(pieces(remove(next, next.mentions[1]))).toEqual(pieces(draft))
})

it('sends the names with their ids and no spaces around the request', () => {
  expect(pieces({ text: '  @Pulso  ', mentions: [{ at: 2, piece: pulso }] })).toEqual([pulso])
  expect(pieces(draft)).toEqual([
    { kind: 'text', text: 'Troca ' }, pulso, { kind: 'text', text: ' por ' }, brisa, { kind: 'text', text: ' já' },
  ])
})

it('searches only after an @ that starts a word and is not a name', () => {
  expect(searched(draft, 12)).toBeUndefined()
  expect(searched({ text: 'eu@exemplo', mentions: [] }, 10)).toBeUndefined()
  expect(searched({ text: 'toca @ 22h', mentions: [] }, 10)).toBeUndefined()
  expect(searched({ text: '@maré → b', mentions: [] }, 9)).toEqual({ at: 0, words: 'maré → b' })
})

it('finds what is in the Sala by name, without accents, and knows what left', () => {
  const { state } = scenes.playing, all = options(state)
  const names = (words: string) => search(all, words).map(({ piece }) => piece.name)
  expect(names('mare')).toEqual(['Maré', 'Maré → Brisa'])
  expect(names('MARÉ -> b')).toEqual(['Maré → Brisa'])
  expect(names('pul')).toEqual(['Pulso'])
  const later = options({ ...state, queue: state.queue.slice(1) })
  expect([isThere(brisa, all), isThere(brisa, later), isThere(pulso, later)]).toEqual([true, false, true])
})
