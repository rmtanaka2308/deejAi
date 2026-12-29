import { expect, it } from 'vitest'
import { announcement, applyDraft, changeType, closest, editKey } from './rules'
import { manySongs, scenes } from './scenes'
import type { RoomState } from './state'
import { show } from './testing'
import { transitions } from './texts'

const { playing, accepted, dismissed, suggestionsOff, editing, editingFade, editingApart } = scenes
const { editor } = editing.state

// Part 2 of F1-10: suggestions and the transition editor.

/** The two selects of the editor (Tipo and Duração) and their options. */
function fields({ html }: ReturnType<typeof show>) {
  const editor = html.split('class="panel editor')[1]?.split('</section>')[0] ?? ''
  const selects = [...editor.matchAll(/<select[^>]*>([\s\S]*?)<\/select>/g)].map(([, body]) => body)
  const parse = (body = '') => [...body.matchAll(/<option([^>]*)>([\s\S]*?)<\/option>/g)].map(([, attrs, label]) => ({
    label: label.trim(),
    value: /value="([^"]*)"/.exec(attrs)?.[1] ?? '',
    disabled: /\bdisabled\b/.test(attrs),
    selected: /\bselected\b/.test(attrs),
  }))
  const typeOpts = parse(selects[0]), durationOpts = parse(selects[1]).filter(o => o.value !== '')
  return {
    typeOpts,
    typeNames: typeOpts.map(({ label }) => label.replace(/ \(indisponível\)$/, '')),
    type: typeOpts.filter(o => o.selected).map(({ label }) => label),
    durations: durationOpts.map(({ label }) => label),
    duration: durationOpts.filter(o => o.selected).map(({ label }) => label),
    durationDisabled: /<select[^>]*disabled/.test(selects[1] ? editor.slice(editor.indexOf(selects[1]) - 120, editor.indexOf(selects[1])) : ''),
  }
}
const withEditor = (change: Partial<NonNullable<RoomState['editor']>>): RoomState =>
  ({ ...editing.state, editor: { ...editor, ...change } })

it.each([
  ['playing', ['Sugestão para a próxima', 'Lume · Caio Luz', 'Mesma velocidade e tons que combinam.',
    'Troca de graves · 16 segundos', 'A parte grave de uma música dá lugar à da outra.',
    'Aceitar', 'Dispensar', 'Desligar sugestões']],
  ['accepted', ['Lume ficou em primeiro. Troca de graves por 16 segundos.', 'Desfazer',
    'Lume · Caio Luz', 'Transição · graves · 16 s']],
  ['dismissed', ['Sugestão dispensada. Brisa continua em primeiro.']],
  ['suggestionsOff', ['Sugestões desligadas. A fila continua em ordem automática.', 'Ativar sugestões']],
  ['editing', ['Transição · Maré → Brisa', 'Salvar transição', 'Fechar', 'Troca suave', '4 compassos · 8 s',
    'Os ritmos combinam. Só os sons mais baixos mudam de uma vez.', 'Aceitar · Tab', 'Dispensar · Esc']],
  ['editingFade', ['Transição · Maré → Brisa', 'Salvar transição', 'Fechar', 'Subida']],
] as const)('shows the approved content of the scene: %s', (scene, contents) => {
  const page = show(scenes[scene].state)
  // The buttons of the editor use accessible names where needed (e.g. "Salvar transição").
  for (const content of contents) expect(scene.startsWith('editing') ? page.heard : page.text).toContain(content)
  if (scene !== 'playing' && scene !== 'editing') expect(page.text).not.toContain('Aceitar')
  for (const gone of ['Gostei', 'Avaliar', 'aprendeu', 'Assistente']) expect(page.text).not.toContain(gone)
})

it('shows a song moved by the person like the others', () => {
  const { state } = accepted, [moved, ...others] = state.queue
  expect(moved.fixed).toBe(true)
  expect(show(state).html).toBe(show({ ...state, queue: [{ ...moved, fixed: undefined }, ...others] }).html)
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

it('says what became of the suggestion to who does not see the card go away', () => {
  const { suggestion, ...rest } = playing.state
  const [brisa, lume, pulso] = rest.queue
  // The engine sends no notice about it. The scenes of the design have one.
  expect(announcement(playing.state, { ...rest, queue: [lume, brisa, pulso] })).toBe('Lume ficou em primeiro.')
  // Dismissed, or no longer true.
  expect(announcement(playing.state, rest)).toBe('Sugestão retirada.')
  // Turning them off already says it.
  expect(announcement(playing.state, { ...rest, suggestionsOn: false })).not.toContain('retirada')
  // Another one took its place.
  const other = { ...playing.state, suggestion: { ...suggestion!, id: 'other', song: pulso } }
  expect(announcement(playing.state, other)).toMatch(/^Sugestão para a próxima: Pulso\./)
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
  const { typeNames } = fields(page)
  expect(typeNames).toEqual(['Troca suave', 'Troca de graves', 'Subida', 'Corte seco'])
  expect(page.text).toContain('A música atual some enquanto a próxima vem subindo. O grave da próxima só entra no fim.')
  expect(page.heard).not.toMatch(/fade|crossfade/i)
  const cut = fields(show(withEditor({ transition: { type: 'cut', beats: 0, seconds: 0 }, suggestion: undefined })))
  expect(cut).toMatchObject({ type: ['Corte seco'], durations: [] })
  const apart = show(editingApart.state)
  const blocked = fields(apart).typeOpts
  expect(blocked.map(({ disabled }) => disabled)).toEqual([true, true, false, false])
  // The reason is shown outside the <select>, so keyboard and screen-reader users always see it.
  expect(apart.text).toContain('Troca suave, Troca de graves: As velocidades são distantes, e as batidas brigariam.')
})

it('shows the description and name of the chosen transition clearly', () => {
  for (const type of ['crossfade', 'bassSwap', 'fade', 'cut'] as const) {
    const transition = { type, ...editor.choices[type].durations[1] ?? { beats: 0, seconds: 0 } }
    const state = withEditor({ transition, suggestion: undefined })
    const page = show(state)
    const [name] = fields(page).type
    expect(page.html).toContain(`Tipo: ${name}.`)
    expect(page.text).toContain(transitions[type].help)
  }
})

it('offers only the durations that fit, with the reason of the limit beside them', () => {
  const page = show(editingFade.state)
  expect(fields(page)).toMatchObject({ durations: ['2 s', '3 s', '6 s'], duration: ['3 s'] })
  expect(page.text).toContain('Uma subida mais longa deixaria o som baixo por tempo demais.')
  const smooth = show(editing.state)
  expect(fields(smooth).durations).toEqual(['2 compassos · 4 s', '4 compassos · 8 s', '8 compassos · 16 s'])
  expect(smooth.text).toContain('Maré só tem mais 16 segundos para dividir com Brisa.')
  expect(smooth.text).not.toContain('Uma subida mais longa')
})

it('starts another type with its usual duration while the person has not picked one', () => {
  const rise = { type: 'fade', beats: 4, seconds: 3 }
  expect(changeType(editor, 'fade')).toEqual(rise)
  expect(changeType(editor, 'bassSwap')).toEqual({ type: 'bassSwap', beats: 16, seconds: 8 })
  expect(changeType(editor, 'cut')).toEqual({ type: 'cut', beats: 0, seconds: 0 })
  // Leaving a cut, which has no duration to compare with, does not fall on the shortest one.
  const cut = { ...editor, transition: { type: 'cut', beats: 0, seconds: 0 } } as const
  expect(changeType(cut, 'crossfade')).toEqual({ type: 'crossfade', beats: 16, seconds: 8 })
  expect(changeType(cut, 'fade')).toEqual(rise)
})

it('keeps the duration picked by hand in another type, as close as fits in seconds', () => {
  const [short, , long] = editor.choices.crossfade.durations.map(d => ({ type: 'crossfade' as const, ...d }))
  // 4 seconds are 8 beats, but 8 beats of a rise take 6 seconds. The person sees seconds.
  expect(changeType(editor, 'fade', short)).toEqual({ type: 'fade', beats: 4, seconds: 3 })
  expect(changeType(editor, 'fade', long)).toEqual({ type: 'fade', beats: 8, seconds: 6 })
  expect(changeType(editor, 'bassSwap', { type: 'fade', beats: 8, seconds: 6 })).toEqual({ type: 'bassSwap', beats: 8, seconds: 4 })
  expect(changeType(editor, 'cut', long)).toEqual({ type: 'cut', beats: 0, seconds: 0 })
  // Back in the first type, what was picked is worth more than what was there.
  expect(changeType(editor, 'crossfade', long)).toEqual(long)
})

it('brings the original duration back with the original type', () => {
  const sixteen = { type: 'crossfade', beats: 32, seconds: 16 } as const
  const back = changeType({ ...editor, transition: sixteen }, 'crossfade')
  expect(back).toEqual(sixteen)
  expect(applyDraft({ ...editor, transition: sixteen }, back)).toEqual({ type: 'cancelTransition' })
})

it('moves to the closest duration in seconds when the one in use no longer fits', () => {
  const [short, medium, long] = editor.choices.crossfade.durations
  const fewer = (durations: typeof editor.choices.crossfade.durations) =>
    withEditor({ choices: { ...editor.choices, crossfade: { durations, usual: durations[0].beats } } })
  expect(closest(fewer([short, medium]).editor!, { type: 'crossfade', ...long })).toEqual({ type: 'crossfade', ...medium })
  expect(closest(fewer([short, medium]).editor!, { type: 'crossfade', ...medium })).toEqual({ type: 'crossfade', ...medium })
  // The screen shows the closest duration that fits, and Salvar becomes enabled because it differs from the saved one.
  const page = show(fewer([short, long]))
  expect(fields(page).duration).toEqual(['2 compassos · 4 s'])
  expect(page.click('Salvar transição')).toEqual(
    [{ type: 'applyTransition', songId: 'brisa', transition: { type: 'crossfade', beats: 8 } }])
  // Two lengths can look the same in seconds, and each one can still be chosen.
  const alike = [{ beats: 8, seconds: 3 }, { beats: 16, seconds: 3 }]
  expect(closest(fewer(alike).editor!, { type: 'crossfade', ...alike[1] })).toEqual({ type: 'crossfade', ...alike[1] })
})

it('uses the lengths of ADR 0009 in every scene', () => {
  const lengths = { fade: [2, 4, 8], crossfade: [8, 16, 32], bassSwap: [8, 16, 32], cut: [0] }
  for (const { state } of Object.values(scenes) as { state: RoomState }[]) {
    const { queue, playback, suggestion, editor } = state
    const used = [...queue.map(s => s.transition), playback?.mix?.transition, suggestion?.transition,
      editor?.transition, editor?.suggestion?.transition]
    for (const transition of used) if (transition) expect(lengths[transition.type]).toContain(transition.beats)
    for (const type of ['fade', 'crossfade', 'bassSwap'] as const) {
      const { durations = [], usual } = editor?.choices[type] ?? {}
      for (const { beats } of durations) expect(lengths[type]).toContain(beats)
      if (durations.length) expect(durations.map(d => d.beats)).toContain(usual)
    }
  }
})

it('applies type and duration as one edit, and cancelling changes nothing', () => {
  expect(applyDraft(editor, { type: 'fade', beats: 8, seconds: 6 })).toEqual(
    { type: 'applyTransition', songId: 'brisa', transition: { type: 'fade', beats: 8 } })
  expect(applyDraft(editor, { type: 'crossfade', beats: 8, seconds: 4 })).toEqual(
    { type: 'applyTransition', songId: 'brisa', transition: { type: 'crossfade', beats: 8 } })
  expect(applyDraft(editor, { type: 'cut', beats: 0, seconds: 0 })).toEqual(
    { type: 'applyTransition', songId: 'brisa', transition: { type: 'cut', beats: 0 } })
  // Nothing changed, so Salvar stays disabled and Fechar closes without editing.
  expect(applyDraft(editor, editor.transition)).toEqual({ type: 'cancelTransition' })
  const unchanged = show(editing.state)
  expect(unchanged.button('Salvar transição').props).toMatchObject({ disabled: true, 'aria-disabled': true })
  expect(unchanged.click('Salvar transição')).toEqual([])
  expect(unchanged.click('Fechar')).toEqual([{ type: 'cancelTransition' }])
})

it('explains why a transition about to start can no longer be changed', () => {
  const late = 'A troca para esta música já vai começar.'
  const [first, ...others] = editing.state.queue
  const page = show({ ...editing.state, queue: [{ ...first, blocked: late }, ...others] })
  expect(page.button('Salvar transição').props).toMatchObject({ disabled: true, 'aria-disabled': true })
  expect(page.text).toContain(late)
  expect(page.click('Salvar transição')).toEqual([])
  expect(page.text).not.toContain('Aceitar')
  expect(page.click('Fechar')).toEqual([{ type: 'cancelTransition' }])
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

it('shows a status in the transition button place instead of hiding it when a ready song has no transition yet', () => {
  const [first, second, third] = playing.state.queue
  const preparing = show({
    ...playing.state,
    queue: [{ ...first, ready: true, transition: undefined }, second, third],
  })
  expect(preparing.buttons.some(button => /^Transição/.test(button.name) && button.name.includes(first.name))).toBe(false)
  expect(preparing.text).toContain('Preparando transição…')

  const tooLate = show({
    ...playing.state,
    queue: [{ ...first, ready: true, transition: undefined, blocked: 'A troca para esta música já vai começar.',
      transitionBlocked: 'Não vai dar tempo de mudar a transição.' }, second, third],
  })
  expect(tooLate.text).toContain('Não vai dar tempo')
  expect(tooLate.text).not.toContain('Preparando transição…')
})
