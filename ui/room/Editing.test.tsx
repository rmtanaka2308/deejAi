import { expect, it } from 'vitest'
import { announcement, applyDraft, closest, editKey } from './rules'
import { manySongs, scenes } from './scenes'
import type { RoomState } from './state'
import { show } from './testing'

const { playing, accepted, dismissed, suggestionsOff, editing, editingFade, editingApart } = scenes
const { editor } = editing.state

// Part 2 of F1-10: suggestions and the transition editor.

/** The options of each field of the editor, in order. */
const fields = (html: string) => (html.match(/<select.*?<\/select>/g) ?? [])
  .map(field => field.match(/<option.*?<\/option>/g)!.map(option => option.replace(/<[^>]+>/g, '')))
const withEditor = (change: Partial<NonNullable<RoomState['editor']>>): RoomState =>
  ({ ...editing.state, editor: { ...editor, ...change } })

it.each([
  ['playing', ['Sugestão para a próxima', 'Lume · Caio Luz', 'Mesma velocidade e tons que combinam.',
    'Troca de graves · 16 segundos', 'A parte grave de uma música dá lugar à da outra.',
    'Aceitar', 'Dispensar', 'Desligar sugestões']],
  ['accepted', ['Lume ficou em primeiro. Troca de graves por 16 segundos.', 'Desfazer',
    'Lume · Caio Luz', 'Posição fixa', 'Transição · graves · 16 s']],
  ['dismissed', ['Sugestão dispensada. Brisa continua em primeiro.']],
  ['suggestionsOff', ['Sugestões desligadas. A fila continua em ordem automática.', 'Ativar sugestões']],
  ['editing', ['Transição · Maré → Brisa', 'Tipo', 'Duração', 'Aplicar', 'Cancelar',
    'Na troca suave, uma música baixa enquanto a outra aumenta.', 'Sugestão · Troca de graves · 16 segundos',
    'Os ritmos combinam. Só os sons mais baixos mudam de uma vez.', 'Aceitar · Tab', 'Dispensar · Esc']],
  ['editingFade', ['Transição · Maré → Brisa', 'Tipo', 'Duração', 'Aplicar', 'Cancelar',
    'A música atual some enquanto a próxima vem subindo. O grave da próxima só entra no fim.']],
] as const)('shows the approved content of the scene: %s', (scene, contents) => {
  const page = show(scenes[scene].state)
  for (const content of contents) expect(page.text).toContain(content)
  if (scene !== 'playing' && scene !== 'editing') expect(page.text).not.toContain('Aceitar')
  for (const gone of ['Gostei', 'Avaliar', 'aprendeu', 'Assistente']) expect(page.text).not.toContain(gone)
})

it('accepts, dismisses and turns suggestions off and on by button', () => {
  expect(show(playing.state).click('Aceitar')).toEqual([{ type: 'acceptSuggestion', suggestionId: 'next' }])
  expect(show(playing.state).click('Dispensar')).toEqual([{ type: 'dismissSuggestion', suggestionId: 'next' }])
  expect(show(playing.state).click('Desligar sugestões')).toEqual([{ type: 'setSuggestions', on: false }])
  expect(show(suggestionsOff.state).click('Ativar sugestões')).toEqual([{ type: 'setSuggestions', on: true }])
  expect(show(editing.state).click('Aceitar · Tab')).toEqual([{ type: 'acceptSuggestion', suggestionId: 'transition' }])
  expect(show(editing.state).click('Dispensar · Esc')).toEqual([{ type: 'dismissSuggestion', suggestionId: 'transition' }])
  // One suggestion at a time: the one of the open editor wins.
  const both = { ...editing.state, suggestion: playing.state.suggestion }
  expect(show(both).text).not.toContain('Sugestão para a próxima')
  expect(announcement(editing.state, both)).toBe('')
  expect(announcement(dismissed.state, playing.state)).toContain('Sugestão para a próxima: Lume')
  expect(announcement(playing.state, accepted.state)).toContain('Lume ficou em primeiro.')
  expect(announcement(playing.state, suggestionsOff.state)).toContain('Sugestões desligadas.')
  expect(announcement(suggestionsOff.state, playing.state)).toContain('Sugestões ativadas.')
  expect(announcement({ ...editing.state, editor: undefined }, editing.state)).toContain('Tab aceita')
  expect(announcement(editing.state, withEditor({ suggestion: undefined }))).toBe('Sugestão retirada.')
})

it('uses Tab and Esc for the suggestion only while editing and until the first change by hand', () => {
  const [tab, escape] = [{ key: 'Tab' }, { key: 'Escape' }]
  // The same rule while a song is being moved and in the editor.
  for (const suggestion of [playing.state.suggestion!, editor.suggestion]) {
    const suggestionId = suggestion.id
    expect(editKey(tab, { suggestion, touched: false })).toEqual({ type: 'acceptSuggestion', suggestionId })
    expect(editKey(escape, { suggestion, touched: false })).toEqual({ type: 'dismissSuggestion', suggestionId })
    // Without an active suggestion Tab moves the focus and Esc gives up the edit.
    for (const edit of [{ suggestion, touched: true }, { touched: false }]) {
      expect(editKey(tab, edit)).toBeUndefined()
      expect(editKey(escape, edit)).toBe('cancel')
    }
    // Shift+Tab always goes back, so nobody gets stuck.
    expect(editKey({ ...tab, shiftKey: true }, { suggestion, touched: false })).toBeUndefined()
  }
  // Outside an edit both keys belong to the browser, and the buttons do not promise them.
  for (const key of [tab, escape]) expect(editKey(key)).toBeUndefined()
  expect(show(playing.state).text).not.toMatch(/· (Tab|Esc)/)
})

it('offers the four transitions in plain words', () => {
  const page = show(editingFade.state)
  expect(fields(page.html)[0]).toEqual(['Troca suave', 'Troca de graves', 'Subida', 'Corte seco'])
  expect(page.text).toContain('A música atual some enquanto a próxima vem subindo. O grave da próxima só entra no fim.')
  expect(page.text).not.toMatch(/fade|crossfade/i)
  const cut = show(withEditor({ transition: { type: 'cut', beats: 0, seconds: 0 }, suggestion: undefined }))
  expect(cut.text).toContain('Uma música para e a outra começa na hora, sem misturar.')
  expect(cut.text).not.toContain('Duração')
  const blocked = show(editingApart.state)
  for (const name of ['Troca suave', 'Troca de graves']) {
    expect(blocked.html).toMatch(new RegExp('<option[^>]*disabled[^>]*>' + name))
    expect(blocked.text).toContain(name + ' não está disponível. As velocidades são distantes, e as batidas brigariam.')
  }
  expect(blocked.html).not.toMatch(/<option[^>]*disabled[^>]*>(Subida|Corte seco)/)
})

it('offers only the durations that fit, with the reason of the limit beside them', () => {
  const page = show(editingFade.state)
  expect(fields(page.html)[1]).toEqual(['2 segundos', '3 segundos', '6 segundos'])
  expect(page.html).toMatch(/<option[^>]*selected[^>]*>3 segundos/)
  expect(page.text).toContain('Uma subida mais longa deixaria o som baixo por tempo demais.')
  const smooth = show(editing.state)
  expect(fields(smooth.html)[1]).toEqual(['4 segundos', '8 segundos', '16 segundos'])
  expect(smooth.text).toContain('Maré só tem mais 16 segundos para dividir com Brisa.')
  expect(smooth.text).not.toContain('Uma subida mais longa')
  // Another type keeps the closest duration that fits.
  expect(closest(editor, 'fade', 32)).toEqual({ type: 'fade', beats: 8, seconds: 6 })
  expect(closest(editor, 'bassSwap', 4)).toEqual({ type: 'bassSwap', beats: 8, seconds: 4 })
  expect(closest(editor, 'crossfade', 16)).toEqual({ type: 'crossfade', beats: 16, seconds: 8 })
  expect(closest(editor, 'cut', 16)).toEqual({ type: 'cut', beats: 0, seconds: 0 })
})

it('uses the lengths of ADR 0009 in every scene', () => {
  const lengths = { fade: [2, 4, 8], crossfade: [8, 16, 32], bassSwap: [8, 16, 32], cut: [0] }
  for (const { state } of Object.values(scenes) as { state: RoomState }[]) {
    const { queue, playback, suggestion, editor } = state
    const used = [...queue.map(s => s.transition), playback?.mix?.transition, suggestion?.transition,
      editor?.transition, editor?.suggestion?.transition]
    for (const transition of used) if (transition) expect(lengths[transition.type]).toContain(transition.beats)
    for (const type of ['fade', 'crossfade', 'bassSwap'] as const)
      for (const { beats } of editor?.choices[type].durations ?? []) expect(lengths[type]).toContain(beats)
  }
})

it('applies type and duration as one edit, and cancelling changes nothing', () => {
  expect(applyDraft(editor, { type: 'fade', beats: 8, seconds: 6 })).toEqual(
    { type: 'applyTransition', songId: 'brisa', transition: { type: 'fade', beats: 8 } })
  expect(applyDraft(editor, { type: 'crossfade', beats: 8, seconds: 4 })).toEqual(
    { type: 'applyTransition', songId: 'brisa', transition: { type: 'crossfade', beats: 8 } })
  expect(applyDraft(editor, { type: 'cut', beats: 0, seconds: 0 })).toEqual(
    { type: 'applyTransition', songId: 'brisa', transition: { type: 'cut', beats: 0 } })
  // Nothing changed, so there is nothing to undo later.
  expect(applyDraft(editor, editor.transition)).toEqual({ type: 'cancelTransition' })
  expect(show(editing.state).click('Aplicar')).toEqual([{ type: 'cancelTransition' }])
  expect(show(editing.state).click('Cancelar')).toEqual([{ type: 'cancelTransition' }])
})

it('explains why a transition about to start can no longer be changed', () => {
  const late = 'A troca para esta música já vai começar.'
  const [first, ...others] = editing.state.queue
  const page = show({ ...editing.state, queue: [{ ...first, blocked: late }, ...others] })
  expect(page.button('Aplicar').props).toMatchObject({ 'aria-disabled': true })
  expect(page.explanation('Aplicar')).toBe(late)
  expect(page.click('Aplicar')).toEqual([])
  expect(page.text).not.toContain('Aceitar')
  expect(page.click('Cancelar')).toEqual([{ type: 'cancelTransition' }])
})

it('says which row is being changed, and the same button closes the editor', () => {
  const page = show(editing.state)
  expect(page.button(/^Transição.*Brisa/).props['aria-expanded']).toBe(true)
  expect(page.button(/^Transição.*Lume/).props['aria-expanded']).toBe(false)
  expect(page.click(/^Transição.*Brisa/)).toEqual([{ type: 'cancelTransition' }])
  expect(page.click(/^Transição.*Lume/)).toEqual([{ type: 'editTransition', songId: 'lume' }])
})

it('keeps whole names in the suggestion and in the editor', () => {
  const long = manySongs(10, true)
  const [first, second] = long.queue
  const offer = show({ ...long, suggestion: { ...playing.state.suggestion!, song: second } })
  expect(offer.text.split(second.name)).toHaveLength(3)
  const open = show({ ...long, editor: { ...editor, songId: second.id, from: first.name } })
  expect(open.text).toContain(`Transição · ${first.name} → ${second.name}`)
})
