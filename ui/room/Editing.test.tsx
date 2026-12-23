import { expect, it } from 'vitest'
import { applyDraft, announcement, checkDuration, editKey } from './rules'
import { scenes } from './scenes'
import { show } from './testing'

const { playing, accepted, dismissed, suggestionsOff, editing, editingFade } = scenes

// Part 2 of F1-10: suggestions and the transition editor.

it.each([
  ['playing', ['Sugestão para a próxima', 'Lume · Caio Luz', 'Mesma velocidade e tons que combinam.',
    'Troca de graves · 16 segundos', 'A parte grave de uma música dá lugar à da outra.',
    'Aceitar', 'Dispensar', 'Desligar sugestões']],
  ['accepted', ['Lume ficou em primeiro. Troca de graves por 16 segundos.', 'Desfazer',
    'Lume · Caio Luz', 'Posição fixa', 'Transição · graves · 16 s']],
  ['dismissed', ['Sugestão dispensada. Brisa continua em primeiro.']],
  ['suggestionsOff', ['Sugestões desligadas. A fila continua em ordem automática.', 'Ativar sugestões']],
  ['editing', ['Transição · Maré → Brisa', 'Tipo', 'Duração em segundos', 'Aplicar', 'Cancelar',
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
  const options = page.html.match(/<option.*?<\/option>/g)!.map(o => o.replace(/<[^>]+>/g, ''))
  expect(options).toEqual(['Troca suave', 'Troca de graves', 'Uma de cada vez', 'Corte seco'])
  expect(page.text).toContain('A música atual diminui até sumir. Só então a próxima começa baixinho e vai aumentando.')
  expect(page.text).toContain('A duração é a da saída. A entrada leva metade desse tempo.')
  expect(page.text).toContain('De 2 a 8 segundos')
  expect(page.text).not.toMatch(/fade|crossfade/i)
  const editor = { ...editing.state.editor, transition: { type: 'cut' as const, seconds: 0 }, suggestion: undefined }
  const cut = show({ ...editing.state, editor })
  expect(cut.text).toContain('Uma música para e a outra começa na hora, sem misturar.')
  expect(cut.text).not.toContain('Duração')
  const apart = 'As velocidades são distantes, e as batidas brigariam.'
  const blocked = show({ ...editing.state, editor: { ...editing.state.editor,
    limits: { ...editing.state.editor.limits, bassSwap: { min: 0, max: 0, blocked: apart } } } })
  expect(blocked.html).toMatch(/<option[^>]*disabled[^>]*>Troca de graves/)
  expect(blocked.text).toContain(apart)
})

it('checks the duration before applying and explains the limit', () => {
  const { crossfade } = editing.state.editor.limits
  expect(checkDuration('30', crossfade)).toEqual({ seconds: 30 })
  for (const text of ['', 'oito', '1', '31', '-8', '7.5'])
    expect(checkDuration(text, crossfade)).toEqual({
      error: 'Escolha um número inteiro de 2 a 30. Maré só tem mais 30 segundos para dividir com Brisa.' })
})

it('applies type and duration as one edit, and cancelling changes nothing', () => {
  const { editor } = editing.state
  expect(applyDraft(editor, { type: 'fade', seconds: 6 })).toEqual(
    { type: 'applyTransition', songId: 'brisa', transition: { type: 'fade', seconds: 6 } })
  expect(applyDraft(editor, { type: 'cut', seconds: 8 })).toEqual(
    { type: 'applyTransition', songId: 'brisa', transition: { type: 'cut', seconds: 0 } })
  // Nothing changed, so there is nothing to undo later.
  expect(applyDraft(editor, editor.transition)).toEqual({ type: 'cancelTransition' })
  expect(applyDraft(editor, { type: 'fade', seconds: 20 })).toBeUndefined()
  expect(show(editing.state).click('Cancelar')).toEqual([{ type: 'cancelTransition' }])
})
