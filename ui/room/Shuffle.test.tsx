// Acceptance tests for shuffle on the screen of the Sala (#210, RF-31). Where the button is, how it looks and what the keys
// do on it need a real page: selfTest/testShuffle.tsx.
import { afterEach, beforeEach, expect, it, vi } from 'vitest'
import type { Transport } from '../commands'
import type { Request } from '../contract.generated'
import { createRoom } from './connection'
import { scenes } from './scenes'
import type { RoomState } from './state'
import { show } from './testing'

const { automaticOrder: _, ...rest } = scenes.playing.state as RoomState
const automatic: RoomState = { ...rest, automaticOrder: true }, shuffled: RoomState = { ...rest, shuffle: true }

it('has one button in the player, which tells whether it is on also without the color', () => {
  for (const [state, on] of [[automatic, false], [shuffled, true]] as const) {
    const page = show(state)
    // The name is the same on and off, because a screen reader already says if it is pressed.
    expect(page.button('Aleatório').props).toMatchObject({ 'aria-pressed': on, 'data-tip': 'Aleatório' })
    const drawn = /<button[^>]*aria-label="Aleatório"[^]*?<\/button>/.exec(page.html)![0]
    expect(drawn).toContain('lucide-shuffle')
    expect(drawn.includes('class="dot"')).toBe(on)
    expect(page.html.split('aria-label="Fila"')[0]).toContain(drawn)
    expect(page.click('Aleatório')).toEqual([{ type: 'setShuffle', on: !on }])
  }
})

it('says beside the title of the queue who chooses the order', () => {
  expect(show(automatic).text).toContain('Fila · 3 Ordem automática')
  expect(show(shuffled).text).toContain('Fila · 3 Aleatório')
  expect(show(rest).text).not.toMatch(/Ordem automática|Aleatório/)
  // Nothing else on the screen may promise the automatic order.
  expect(show({ ...shuffled, suggestion: undefined, suggestionsOn: false }).text).not.toMatch(/ordem automática/i)
})

// The piece between the engine and the screen. The answers are the ones of chat/tests/ShuffleRequestTests.cpp.

beforeEach(() => {
  vi.useFakeTimers()
  vi.stubGlobal('document', Object.assign(new EventTarget(), { visibilityState: 'visible' }))
})
afterEach(() => {
  vi.useRealTimers()
  vi.unstubAllGlobals()
})

it('asks the engine to change it, shows what the engine says, and why it could not', async () => {
  const text = 'Não foi possível mudar o modo agora. Tente de novo.'
  const asked: Request[] = []
  const room = (revision: number, more: object) => ({ revision, blocked: {}, queue: [], notices: [], ...more })
  let now = room(1, { automaticOrder: true }), refuses = false
  const transport = {
    async send(request: string) {
      const { op, ...question } = JSON.parse(request)
      const done = { revision: 0, canUndo: false, canRedo: false }
      if (op !== 'room') return JSON.stringify({ ok: true, ...done, room: now })
      asked.push({ op, ...question })
      if (refuses) return JSON.stringify({ ok: false, ...done, error: { code: 'GroupAlreadyActive', path: 'action', message: text } })
      now = room(now.revision + 1, question.action.on ? { shuffle: true } : { automaticOrder: true })
      return JSON.stringify({ ok: true, ...done, room: now })
    },
    listen: () => () => {},
  } as Transport
  const { subscribe, state, act } = createRoom(transport)
  const leave = subscribe(() => {})
  await vi.advanceTimersByTimeAsync(1)
  expect(state()).toMatchObject({ automaticOrder: true })
  expect(state()).not.toHaveProperty('shuffle')

  act({ type: 'setShuffle', on: true })
  await vi.advanceTimersByTimeAsync(1)
  expect(asked).toEqual([{ op: 'room', action: { kind: 'setShuffle', on: true } }])
  expect(state()).toMatchObject({ shuffle: true })
  expect(state()).not.toHaveProperty('automaticOrder')

  refuses = true
  act({ type: 'setShuffle', on: false })
  await vi.advanceTimersByTimeAsync(1)
  expect(state()).toMatchObject({ shuffle: true, notices: [{ tone: 'warning', text, actions: ['dismiss'] }] })
  leave()
})
