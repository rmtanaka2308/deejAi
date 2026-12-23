import { expect, it } from 'vitest'
import { announcement, applyDraft, changeType, editKey } from './rules'
import { scenes } from './scenes'
import { show } from './testing'

const { playing, accepted, dismissed, suggestionsOff, editing, editingFade } = scenes

// Part 2 of F1-10: suggestions and the transition editor.

const options = (html: string) => html.match(/<option.*?<\/option>/g)?.map(o => o.replace(/<[^>]+>/g, '')) ?? []

it.each([
  ['playing', ['Sugestão para a próxima', 'Lume · Caio Luz', 'Mesma velocidade e tons que combinam.',
    'Troca de graves · 16 segundos', 'A parte grave de uma música dá lugar à da outra.',
    'Aceitar', 'Dispensar', 'Desligar sugestões']],
  ['accepted', ['Lume ficou em primeiro. Troca de graves por 16 segundos.', 'Desfazer',
    'Lume · Caio Luz', 'Posição fixa', 'Transição · graves · 16 s']],
  ['dismissed', ['Sugestão dispensada. Brisa continua em primeiro.']],
  ['suggestionsOff', ['Sugestões desligadas. A fila continua em ordem automática.', 'Ativar sugestões']],
  ['editing', ['Transição · Maré → Brisa', 'Tipo', 'Duração', '4 segundos', '8 segundos', '16 segundos', 'Aplicar', 'Cancelar',
    'Na troca suave, uma música baixa enquanto a outra aumenta.', 'Sugestão · Troca de graves · 16 segundos',
    'Os ritmos combinam. Só os sons mais baixos mudam de uma vez.', 'Aceitar · Tab', 'Dispensar · Esc']],
] as const)('shows the approved content of the scene: %s', (scene, contents) => {
  const page = show(scenes[scene].state)
  for (const content of contents) expect(page.text).toContain(content)
  if (scene !== 'playing' && scene !== 'editing') expect(page.text).not.toContain('Aceitar')
})

it('accepts, dismisses and turns suggestions off and on by button', () => {
  expect(show(playing.state).click('Aceitar')).toEqual([{ type: 'acceptSuggestion', suggestionId: 'next' }])
  expect(show(playing.state).click('Dispensar')).toEqual([{ type: 'dismissSuggestion', suggestionId: 'next' }])
  expect(show(playing.state).click('Desligar sugestões')).toEqual([{ type: 'setSuggestions', on: false }])
  expect(show(suggestionsOff.state).click('Ativar sugestões')).toEqual([{ type: 'setSuggestions', on: true }])
  expect(show(editing.state).click('Aceitar · Tab')).toEqual([{ type: 'acceptSuggestion', suggestionId: 'transition' }])
  // One suggestion at a time: the one of the open editor wins.
  const both = show({ ...editing.state, suggestion: playing.state.suggestion })
  expect(both.text).not.toContain('Sugestão para a próxima')
  expect(announcement(dismissed.state, playing.state)).toContain('Sugestão para a próxima: Lume')
  expect(announcement(playing.state, accepted.state)).toContain('Lume ficou em primeiro.')
})

it('uses Tab and Esc for the suggestion only while editing and until the first change by hand', () => {
  const { suggestion } = editing.state.editor
  const [tab, escape] = [{ key: 'Tab' }, { key: 'Escape' }]
  expect(editKey(tab, { suggestion, touched: false })).toEqual({ type: 'acceptSuggestion', suggestionId: 'transition' })
  expect(editKey(escape, { suggestion, touched: false })).toEqual({ type: 'dismissSuggestion', suggestionId: 'transition' })
  // Without an active suggestion Tab moves the focus and Esc gives up the edit.
  for (const edit of [{ suggestion, touched: true }, { touched: false }]) {
    expect(editKey(tab, edit)).toBeUndefined()
    expect(editKey(escape, edit)).toBe('cancel')
  }
  // Shift+Tab always goes back, so nobody gets stuck.
  expect(editKey({ ...tab, shiftKey: true }, { suggestion, touched: false })).toBeUndefined()
  // Outside an edit both keys belong to the browser, and the buttons do not promise them.
  for (const key of [tab, escape]) expect(editKey(key)).toBeUndefined()
  expect(show(playing.state).text).not.toMatch(/· (Tab|Esc)/)
})

it('offers the four transitions in plain words', () => {
  const page = show(editingFade.state)
  expect(options(page.html).slice(0, 4)).toEqual(['Troca suave', 'Troca de graves', 'Uma de cada vez', 'Corte seco'])
  expect(page.text).toContain('A música atual diminui até sumir. Só então a próxima começa baixinho e vai aumentando.')
  expect(page.text).toContain('A duração é a da saída. A entrada leva metade desse tempo.')
  expect(page.text).not.toMatch(/fade|crossfade/i)
  const editor = { ...editing.state.editor, transition: { type: 'cut' as const, beats: 0, seconds: 0 }, suggestion: undefined }
  const cut = show({ ...editing.state, editor })
  expect(cut.text).toContain('Uma música para e a outra começa na hora, sem misturar.')
  expect(cut.text).not.toContain('Duração')
  const apart = 'As velocidades são distantes, e as batidas brigariam.'
  const blocked = show({ ...editing.state, editor: { ...editing.state.editor,
    choices: { ...editing.state.editor.choices, bassSwap: { durations: [], blocked: apart } } } })
  expect(blocked.html).toMatch(/<option[^>]*disabled[^>]*>Troca de graves/)
  expect(blocked.text).toContain(apart)
})

it('offers only the durations that fit, with the reason of the limit beside them', () => {
  const page = show(editingFade.state)
  expect(options(page.html).slice(4)).toEqual(['4 segundos', '8 segundos'])
  expect(page.html).toMatch(/<option[^>]*selected[^>]*>4 segundos/)
  expect(page.text).toContain('Uma saída mais longa deixaria a música baixa por tempo demais.')
  expect(show(editing.state).text).not.toContain('Uma saída mais longa')
  // Another type keeps the closest duration that fits.
  const { editor } = editing.state
  const long = { type: 'crossfade', beats: 32, seconds: 16 } as const
  expect(changeType(editor, long, 'fade')).toEqual({ type: 'fade', beats: 16, seconds: 8 })
  expect(changeType(editor, { type: 'fade', beats: 8, seconds: 4 }, 'bassSwap')).toEqual({ type: 'bassSwap', beats: 16, seconds: 8 })
  expect(changeType(editor, long, 'cut')).toEqual({ type: 'cut', beats: 0, seconds: 0 })
})

it('applies type and duration as one edit, and cancelling changes nothing', () => {
  const { editor } = editing.state
  expect(applyDraft(editor, { type: 'fade', beats: 8, seconds: 4 })).toEqual(
    { type: 'applyTransition', songId: 'brisa', transition: { type: 'fade', beats: 8 } })
  expect(applyDraft(editor, { type: 'cut', beats: 0, seconds: 0 })).toEqual(
    { type: 'applyTransition', songId: 'brisa', transition: { type: 'cut', beats: 0 } })
  // Nothing changed, so there is nothing to undo later.
  expect(applyDraft(editor, editor.transition)).toEqual({ type: 'cancelTransition' })
  expect(show(editing.state).click('Cancelar')).toEqual([{ type: 'cancelTransition' }])
})
