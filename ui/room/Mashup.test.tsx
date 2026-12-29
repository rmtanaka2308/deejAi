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

/** The songs of a list of the panel: which one is chosen, and which ones cannot be. */
function list(html: string, name: string) {
  const select = new RegExp(`<select[^>]*aria-label="${name}"[^]*?</select>`).exec(html)?.[0] ?? ''
  const songs = [...select.matchAll(/<option([^>]*)>([^<]*)/g)].map(([, about, song]) => ({ about, song }))
  const those = (word: string) => songs.filter(({ about }) => about.includes(word)).map(({ song }) => song)
  return { songs: songs.map(({ song }) => song), chosen: those('selected'), blocked: those('disabled') }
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

it('offers every song of the Sala for each part, with the best pair already chosen, in the place of the queue', () => {
  const page = show(scenes.mashup.state)
  expect(page.text).toContain('Mashup Voz de uma música sobre a base de outra')
  // In the order in which they play.
  const songs = ['Cais', 'Maré', 'Brisa', 'Lume', 'Pulso']
  expect(list(page.html, 'Escolher voz')).toEqual({ songs, chosen: ['Maré'], blocked: ['Lume'] })
  expect(list(page.html, 'Escolher base')).toEqual({ songs, chosen: ['Lume'], blocked: ['Maré'] })
  expect(page.click('Aceitar mashup')).toEqual([{ type: 'makeMashup', voiceId: 'mare', baseId: 'lume' }])
  expect(page.click('Voltar à fila')).toEqual([{ type: 'cancelMashup' }])
  expect(page.names).not.toContain('Remover Brisa')
  expect(page.names).toContain('Pausar')
  // The other pairs that fit, each with its reason. The one already chosen has nothing to press.
  expect(page.text).toContain('Sugestões')
  expect(page.text).toContain('O tom combina se a voz subir um pouco.')
  expect(page.names.filter(name => name.startsWith('Escolher')))
    .toEqual(['Escolher Brisa sobre Pulso', 'Escolher Lume sobre Maré', 'Escolher Pulso sobre Cais'])
})

it('leaves out of the lists the songs that are mashups already', () => {
  const choosing = (mashups: string[]): RoomState => ({ ...scenes.mashup.state, mashup: { kind: 'choosing', pairs: [], mashups } })
  const page = show(choosing(['cais', 'brisa']))
  for (const side of ['Escolher voz', 'Escolher base']) expect(list(page.html, side).songs).toEqual(['Maré', 'Lume', 'Pulso'])
  expect(page.click('Aceitar mashup')).toEqual([{ type: 'makeMashup', voiceId: 'mare', baseId: 'lume' }])
  // With nothing else to choose, the engine says why.
  expect(show(choosing(['cais', 'mare', 'brisa', 'lume', 'pulso'])).click('Aceitar mashup'))
    .toEqual([{ type: 'makeMashup', voiceId: 'cais', baseId: 'mare' }])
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
    ['"notices":[{"actions":["undo","dismiss"],"id":"n1","text":"Mashup adicionado ao fim da fila.","tone":"success"}],',
      { notices: [{ id: 'n1', tone: 'success', text: 'Mashup adicionado ao fim da fila.', actions: ['undo', 'dismiss'] }] }],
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
