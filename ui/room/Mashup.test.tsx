// Acceptance tests for the mashup on the screen of the Sala (RF-21, RF-40, #484). Choosing songs in the panel, the focus and
// the keys need a real page: selfTest/testMashup.tsx.
import { afterEach, beforeEach, expect, it, vi } from 'vitest'
import type { Transport } from '../commands'
import type { Request } from '../contract.generated'
import { createRoom } from './connection'
import { announcement } from './rules'
import { scenes } from './scenes'
import type { RoomState } from './state'
import { show } from './testing'

const busy = 'Espere a separação terminar ou cancele para escolher outro par.'

/** The song options of a list of the panel (excluding the empty placeholder): which one is chosen, and which ones cannot be. */
function list(html: string, name: string) {
  const select = new RegExp(`<select[^>]*aria-label="${name}"[^]*?</select>`).exec(html)?.[0] ?? ''
  const songs = [...select.matchAll(/<option([^>]*)>([^<]*)/g)]
    .map(([, about, song]) => ({ about, song }))
    .filter(({ about }) => !about.includes('value=""'))
  const those = (word: string) => songs.filter(({ about }) => about.includes(word)).map(({ song }) => song)
  return { songs: songs.map(({ song }) => song), chosen: those('selected'), blocked: those('disabled') }
}

/** The group of a side (Voz or Base) in the mashup panel. */
function group(html: string, name: 'Voz' | 'Base') {
  return new RegExp(`<div[^>]*aria-label="${name}"[^]*?<\/select>`).exec(html)?.[0] ?? ''
}

// Where it is: Icons.test.tsx.
it('has one button that opens the choice, and waits while a mashup is made', () => {
  expect(show(scenes.playing.state).click('Mashup')).toEqual([{ type: 'chooseMashup' }])
  for (const { state } of [scenes.separating, scenes.building]) {
    const page = show(state)
    expect(page.button('Mashup').props).toMatchObject({ 'aria-disabled': true, 'data-tip': busy })
    expect(page.explanation('Mashup')).toBe(busy)
    expect(page.click('Mashup')).toEqual([])
  }
})

it('offers shortcuts for Tocando agora and Próxima in both Voz and Base, removes both from options, and shows the chosen pair', () => {
  const page = show(scenes.mashup.state)
  expect(page.text).toContain('Mashup Voz de uma música sobre a base de outra')
  // Tocando agora (Maré) and Próxima (Brisa) are offered as shortcuts in both selectors and removed from the <select> options.
  const remaining = ['Lume', 'Pulso']
  expect(list(page.html, 'Escolher voz')).toEqual({ songs: remaining, chosen: [], blocked: ['Lume'] })
  expect(list(page.html, 'Escolher base')).toEqual({ songs: remaining, chosen: ['Lume'], blocked: [] })
  expect(group(page.html, 'Voz')).toContain('Maré')
  expect(group(page.html, 'Base')).toContain('Lume')
  expect(page.button('Voz: tocando agora, Maré').props).toMatchObject({ 'aria-pressed': true })
  expect(page.button('Voz: próxima, Brisa').props).toMatchObject({ 'aria-pressed': false })
  expect(page.button('Base: tocando agora, Maré').props).toMatchObject({ 'aria-disabled': true })
  expect(page.button('Base: próxima, Brisa').props).toMatchObject({ 'aria-pressed': false })
  expect(page.explanation('Base: tocando agora, Maré')).toBe('Esta música já está escolhida na voz.')
  expect(page.click('Aceitar mashup')).toEqual([{ type: 'makeMashup', voiceId: 'mare', baseId: 'lume' }])
  expect(page.click('Voltar à fila')).toEqual([{ type: 'cancelMashup' }])
  expect(page.names).not.toContain('Remover Brisa')
  expect(page.names).toContain('Pausar')
  // The other pairs that fit, each with its reason. The one already chosen has nothing to press.
  expect(page.text).toContain('Sugestões')
  expect(page.text).toContain('O tom combina se a voz subir um pouco.')
  expect(page.names.filter(name => name.startsWith('Escolher')))
    .toEqual(['Escolher Brisa sobre Pulso', 'Escolher Lume sobre Maré'])
})

it('leaves out played songs and suggestions that use them', () => {
  const pair = { voiceId: 'pulso', baseId: 'cais', reason: 'Ritmos parecidos e tons que combinam.' }
  const page = show({ ...scenes.mashup.state, mashup: { kind: 'choosing', pairs: [pair] } })
  expect(page.names).not.toContain('Escolher Pulso sobre Cais')
  expect(page.text).toContain('Nenhum par combina por enquanto. Adicione mais músicas.')
})

it('leaves out of the lists and blocks in shortcuts the songs that are mashups already', () => {
  const choosing = (mashups: string[]): RoomState => ({ ...scenes.mashup.state, mashup: { kind: 'choosing', pairs: [], mashups } })
  const page = show(choosing(['cais', 'brisa']))
  // Maré is the Tocando agora shortcut, Cais and Brisa are mashups, so only Lume and Pulso remain in the selects.
  for (const side of ['Escolher voz', 'Escolher base']) expect(list(page.html, side).songs).toEqual(['Lume', 'Pulso'])
  expect(page.button('Voz: tocando agora, Maré').props).toMatchObject({ 'aria-pressed': true })
  expect(page.button('Voz: próxima').props).toMatchObject({ 'aria-disabled': true })
  expect(page.button('Base: próxima').props).toMatchObject({ 'aria-disabled': true })
  expect(page.explanation('Voz: próxima')).toBe('A próxima música já é um mashup.')
  expect(page.click('Aceitar mashup')).toEqual([{ type: 'makeMashup', voiceId: 'mare', baseId: 'lume' }])
  // With nothing else to choose, no control can submit a mashup as a source.
  const allMashups = show(choosing(['cais', 'mare', 'brisa', 'lume', 'pulso']))
  for (const side of ['Voz', 'Base'] as const) {
    expect(allMashups.button(`${side}: tocando agora`).props).toMatchObject({ 'aria-disabled': true })
    expect(allMashups.button(`${side}: próxima`).props).toMatchObject({ 'aria-disabled': true })
  }
  for (const side of ['Escolher voz', 'Escolher base']) expect(list(allMashups.html, side).songs).toEqual([])
  expect(allMashups.click('Aceitar mashup')).toEqual([])
})

it('keeps the choice safe if the last songs leave while the panel is open', () => {
  const state: RoomState = { ...scenes.mashup.state, played: [], queue: [], mashup: { kind: 'choosing', pairs: [] } }
  const page = show(state)
  expect(page.click('Aceitar mashup')).toEqual([])
  expect(page.click('Voltar à fila')).toEqual([{ type: 'cancelMashup' }])
  const empty = show({ ...state, playback: undefined })
  expect(empty.text).toContain('Comece com suas músicas')
  expect(empty.names).not.toContain('Aceitar mashup')
})

it('handles bridge mashups, transitions, missing songs and duplicates in shortcuts', () => {
  const choose = { kind: 'choosing' as const, pairs: [] }
  // Bridge playing now: never selectable as a source; Próxima (Brisa) stays available and removed from selects.
  const bridgePlaying = show({ ...scenes.bridgePlaying.state, mashup: choose })
  expect(bridgePlaying.button('Voz: tocando agora').props).toMatchObject({ 'aria-disabled': true })
  expect(bridgePlaying.button('Base: tocando agora').props).toMatchObject({ 'aria-disabled': true })
  expect(bridgePlaying.explanation('Voz: tocando agora')).toBe('A música tocando agora já é um mashup.')
  expect(bridgePlaying.button('Voz: próxima, Brisa').props).toMatchObject({ 'aria-pressed': true })
  expect(list(bridgePlaying.html, 'Escolher voz').songs).toEqual(['Lume', 'Pulso'])
  expect(list(bridgePlaying.html, 'Escolher base').songs).toEqual(['Lume', 'Pulso'])

  // Bridge right after current song: Próxima skips the bridge and points to Brisa; bridge is excluded from selects.
  const bridgeNext = show({ ...scenes.bridgeNext.state, mashup: choose })
  expect(bridgeNext.button('Voz: tocando agora, Maré').props).toMatchObject({ 'aria-pressed': true })
  expect(bridgeNext.button('Base: próxima, Brisa').props).toMatchObject({ 'aria-pressed': true })
  expect(list(bridgeNext.html, 'Escolher voz').songs).toEqual(['Lume', 'Pulso'])
  expect(list(bridgeNext.html, 'Escolher base').songs).toEqual(['Lume', 'Pulso'])

  // During a transition, Tocando agora follows the incoming song (mix.to), matching the rest of Room.tsx.
  // Default pair is (Maré, Lume), so Base holds Tocando agora (Lume) and Voz blocks Lume while Próxima (Brisa) stays open.
  const mixing = show({ ...scenes.mixing.state, mashup: choose })
  expect(mixing.button('Base: tocando agora, Lume').props).toMatchObject({ 'aria-pressed': true })
  expect(mixing.button('Voz: tocando agora, Lume').props).toMatchObject({ 'aria-disabled': true })
  expect(mixing.explanation('Voz: tocando agora, Lume')).toBe('Esta música já está escolhida na base.')
  expect(mixing.button('Voz: próxima, Brisa').props).toMatchObject({ 'aria-disabled': undefined })
  expect(list(mixing.html, 'Escolher voz').songs).toEqual(['Maré', 'Pulso'])

  // Empty queue: Próxima is blocked in both selectors.
  const emptyQueue = show({ ...scenes.mashup.state, queue: [], mashup: choose })
  expect(emptyQueue.button('Voz: próxima').props).toMatchObject({ 'aria-disabled': true })
  expect(emptyQueue.button('Base: próxima').props).toMatchObject({ 'aria-disabled': true })
  expect(emptyQueue.explanation('Base: próxima')).toBe('Não há próxima música na fila.')

  // Missing playback: Tocando agora is blocked in both selectors.
  const noPlayback = show({ ...scenes.mashup.state, playback: undefined, mashup: choose })
  expect(noPlayback.button('Voz: tocando agora').props).toMatchObject({ 'aria-disabled': true })
  expect(noPlayback.button('Base: tocando agora').props).toMatchObject({ 'aria-disabled': true })
  expect(noPlayback.explanation('Voz: tocando agora')).toBe('Nenhuma música está tocando agora.')

  // Same song appearing as both current and next does not duplicate the shortcut target or the options.
  // Default pair is (Maré, Brisa): Voz holds Tocando agora (Maré), which blocks Maré in Base, and Próxima is a duplicate.
  const duplicate = show({
    ...scenes.mashup.state,
    queue: [{ ...scenes.mashup.state.playback!.song, ready: true }, ...scenes.mashup.state.queue],
    mashup: choose,
  })
  expect(duplicate.button('Voz: tocando agora, Maré').props).toMatchObject({ 'aria-pressed': true })
  expect(duplicate.button('Base: tocando agora, Maré').props).toMatchObject({ 'aria-disabled': true })
  expect(duplicate.explanation('Base: tocando agora, Maré')).toBe('Esta música já está escolhida na voz.')
  expect(duplicate.button('Voz: próxima').props).toMatchObject({ 'aria-disabled': true })
  expect(duplicate.button('Base: próxima').props).toMatchObject({ 'aria-disabled': true })
  expect(duplicate.explanation('Voz: próxima')).toBe('É a mesma música que está tocando agora.')
  expect(list(duplicate.html, 'Escolher voz').songs).toEqual(['Brisa', 'Lume', 'Pulso'])
  expect(list(duplicate.html, 'Escolher base').songs).toEqual(['Brisa', 'Lume', 'Pulso'])
})

it('keeps both shortcuts working when only the current and next songs exist', () => {
  const twoOnly: RoomState = {
    ...scenes.mashupAlone.state,
    played: undefined,
    queue: [scenes.mashupAlone.state.queue[0]],
  }
  const page = show(twoOnly)
  expect(list(page.html, 'Escolher voz').songs).toEqual([])
  expect(list(page.html, 'Escolher base').songs).toEqual([])
  expect(page.html).toContain('Nenhuma outra música')
  expect(page.button('Voz: tocando agora, Maré').props).toMatchObject({ 'aria-pressed': true })
  expect(page.button('Voz: próxima, Brisa').props).toMatchObject({ 'aria-disabled': true })
  expect(page.button('Base: tocando agora, Maré').props).toMatchObject({ 'aria-disabled': true })
  expect(page.button('Base: próxima, Brisa').props).toMatchObject({ 'aria-pressed': true })
  expect(page.click('Aceitar mashup')).toEqual([{ type: 'makeMashup', voiceId: 'mare', baseId: 'brisa' }])
})

it('says when no two songs fit, and still lets the person try any two', () => {
  const page = show(scenes.mashupAlone.state)
  expect(page.text).toContain('Nenhum par combina por enquanto. Adicione mais músicas.')
  expect(page.text).not.toContain('Sugestões')
  expect(page.click('Aceitar mashup')).toEqual([{ type: 'makeMashup', voiceId: 'mare', baseId: 'brisa' }])
})

it('tells in one place how the work goes, and can stop it', () => {
  for (const [before, state, step, wait, percent] of [
    [scenes.mashup.state, scenes.separating.state, 'Separando as músicas', ' · Menos de 1 min por música.', 42],
    [scenes.separating.state, scenes.building.state, 'Montando o mashup', '', 93],
  ] as const) {
    expect(announcement(before, state)).toBe(step + '.')
    const page = show(state)
    expect(page.text).toContain(`${step} Voz de Maré com a base de Lume${wait} ${percent}%`)
    expect(page.html).toMatch(new RegExp(`<progress[^>]*aria-label="${step}"[^>]*value="${percent}"[^>]*max="100"`))
    expect(page.click('Cancelar')).toEqual([{ type: 'cancelMashup' }])
    // The queue goes on as always.
    expect(page.names).toContain('Remover Brisa')
  }
  // Also when the person takes every song out meanwhile.
  expect(show({ ...scenes.separating.state, playback: undefined, queue: [] }).click('Cancelar')).toEqual([{ type: 'cancelMashup' }])
})

// The piece between the engine and the screen. The texts are the ones of contract/RoomContractTests.cpp.

beforeEach(() => {
  vi.useFakeTimers()
  vi.stubGlobal('document', Object.assign(new EventTarget(), { visibilityState: 'visible' }))
})
afterEach(() => {
  vi.useRealTimers()
  vi.unstubAllGlobals()
})
const pass = () => vi.advanceTimersByTimeAsync(1)

/** The page of an engine that only says this text, with the requests that it got from the person. */
function connect(text: string, beforeSeparating?: () => Promise<string | undefined>) {
  const asked: Request[] = []
  const room = createRoom({
    async send(request: string) {
      const question: Request = JSON.parse(request)
      if (question.op === 'room') asked.push(question)
      return JSON.stringify({ ok: true, revision: 0, canUndo: false, canRedo: false, room: JSON.parse(text) })
    },
    listen: () => () => {},
  } as Transport, beforeSeparating)
  return { ...room, asked, leave: room.subscribe(() => {}) }
}
const said = (part: string) => `{"revision":1,"blocked":{},${part}"queue":[{"id":"s1","name":"Maré","ready":true,"seconds":237},` +
  '{"id":"s2","name":"Lume","ready":true,"seconds":252}],"suggestionsOn":true}'

it('brings what the engine says of the mashup and of its end', async () => {
  const states: [string, Partial<RoomState>][] = [
    ['"mashup":{"kind":"choosing","pairs":[{"baseId":"s2","reason":"Mesmo ritmo e tom.","voiceId":"s1"}]},"notices":[],',
      { mashup: { kind: 'choosing', pairs: [{ voiceId: 's1', baseId: 's2', reason: 'Mesmo ritmo e tom.' }] } }],
    ['"mashup":{"kind":"choosing","mashups":["s2"],"pairs":[]},"notices":[],', { mashup: { kind: 'choosing', pairs: [], mashups: ['s2'] } }],
    ['"mashup":{"base":"Lume","kind":"making","progress":0.42,"step":"separating","voice":"Maré"},"notices":[],',
      { mashup: { kind: 'making', voice: 'Maré', base: 'Lume', step: 'separating', progress: 0.42 } }],
    ['"notices":[{"actions":["undo","dismiss"],"id":"n1","text":"Mashup adicionado entre “Maré” e “Lume”.","tone":"success"}],',
      { notices: [{ id: 'n1', tone: 'success', text: 'Mashup adicionado entre “Maré” e “Lume”.', actions: ['undo', 'dismiss'] }] }],
  ]
  for (const [part, expected] of states) {
    const { state, leave } = connect(said(part))
    await pass()
    expect(state()).toMatchObject(expected)
    leave()
  }
})

it('starts only after what the separation needs, and says why when the person refuses it', async () => {
  const model = { answer: 'Nada foi baixado.' as string | undefined }
  const { act, asked, state, leave } = connect(said('"notices":[],'), async () => model.answer)
  await pass()
  act({ type: 'makeMashup', voiceId: 's1', baseId: 's2' })
  await pass()
  expect(asked).toEqual([])
  expect(state()!.notices).toMatchObject([{ text: 'Nada foi baixado.', actions: ['dismiss'] }])

  model.answer = undefined
  act({ type: 'makeMashup', voiceId: 's1', baseId: 's2' })
  await pass()
  expect(asked).toEqual([{ op: 'room', action: { kind: 'makeMashup', voiceId: 's1', baseId: 's2' } }])
  expect(state()!.notices).toEqual([])
  leave()
})
