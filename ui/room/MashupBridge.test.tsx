// Acceptance tests for #554: bridge mashup as a link between songs, next transition from "A seguir",
// and Mashup choice in the transition editor (RF-40, RF-39, RF-07).
import { afterEach, beforeEach, expect, it, vi } from 'vitest'
import type { Transport } from '../commands'
import type { RoomStatus } from '../contract.generated'
import { createRoom } from './connection'
import { moveKey, moveTo, startMove } from './rules'
import { scenes } from './scenes'
import type { QueuedSong, RoomState } from './state'
import { show } from './testing'

const { playing, editing } = scenes
const [brisa, lume, pulso] = playing.state.queue
const bridgeSong: QueuedSong = {
  id: 'm1',
  name: 'Voz de Brisa com a base de Lume',
  seconds: 20,
  ready: true,
  transitionBlocked: 'O mashup liga as duas músicas sem troca.',
  bridge: { voice: 'Brisa', base: 'Lume' },
}
const bridgedQueue: RoomState = {
  ...playing.state,
  suggestion: undefined,
  queue: [
    brisa,
    bridgeSong,
    { ...lume, transition: undefined, transitionBlocked: 'O mashup liga as duas músicas sem troca.' },
    pulso,
  ],
}

const playerHtml = (html: string) => html.split('aria-label="Reprodução">')[1]?.split('</section>')[0] ?? ''

// Criterion 1: bridge mashup is an icon between the two songs, not a song row, and excluded from count & numbering.
it('shows a bridge mashup as a link icon between its two songs, outside queue count and numbering', () => {
  const page = show(bridgedQueue)
  expect(page.text).toContain('Fila · 3')
  expect(page.text).not.toContain('Fila · 4')
  const songRows = page.html.match(/<li[^>]*data-song="[^"]*"/g) ?? []
  expect(songRows).toHaveLength(3)
  expect(songRows.join(' ')).not.toContain('data-song="m1"')
  expect(page.html).not.toContain('>04<')
  expect(page.names.some(name => name.includes('Tocar Voz de Brisa'))).toBe(false)
  expect(page.names.some(name => name.includes('Remover Voz de Brisa'))).toBe(false)
  const link = page.button(/Mashup.*Brisa.*Lume/i)
  expect(link.props['aria-expanded']).toBeDefined()

  // Separated or non-bridge mashup remains a normal song row.
  const standalone: RoomState = {
    ...bridgedQueue,
    queue: [brisa, { ...bridgeSong, bridge: undefined }, lume, pulso],
  }
  const normal = show(standalone)
  expect(normal.text).toContain('Fila · 4')
  expect(normal.button('Remover Voz de Brisa com a base de Lume')).toBeDefined()
})

// Criterion 2: bridge icon opens small details with voice, base and remove action, with keyboard & screen-reader support.
it('shows who gives the voice and the base in the bridge details and lets the person remove the mashup', () => {
  const page = show(bridgedQueue)
  const link = page.button(/Mashup.*Brisa.*Lume/i)
  expect(link.props['aria-expanded']).toBe(false)
  expect(page.heard).toMatch(/Voz.*Brisa/i)
  expect(page.heard).toMatch(/Base.*Lume/i)
  expect(page.click(/Tirar mashup/i)).toEqual([{ type: 'removeSong', songId: 'm1' }])

  const late = 'A troca para esta música já vai começar.'
  const blocked = show({
    ...bridgedQueue,
    queue: [brisa, { ...bridgeSong, blocked: late }, bridgedQueue.queue[2], pulso],
  })
  expect(blocked.button(/Tirar mashup/i).props['aria-disabled']).toBe(true)
  expect(blocked.explanation(/Tirar mashup/i)).toBe(late)
  expect(blocked.click(/Tirar mashup/i)).toEqual([])
})

// Criterion 3: when the first song plays, "A seguir" shows the next song (not the mashup) and indicates mashup;
// when the bridge mashup itself plays, the player shows it clearly.
it('keeps the bridge visible in "A seguir" while the first song plays and clearly shows when the mashup plays', () => {
  const firstPlaying: RoomState = {
    ...playing.state,
    suggestion: undefined,
    queue: [
      {
        id: 'm0',
        name: 'Voz de Maré com a base de Brisa',
        seconds: 20,
        ready: true,
        transitionBlocked: 'O mashup liga as duas músicas sem troca.',
        bridge: { voice: 'Maré', base: 'Brisa' },
      },
      { ...brisa, transition: undefined, transitionBlocked: 'O mashup liga as duas músicas sem troca.' },
      lume,
    ],
  }
  const page = show(firstPlaying)
  expect(page.player).toContain('A seguir')
  expect(page.player).toContain('Brisa · Lia Vale')
  expect(page.player).not.toContain('Voz de Maré com a base de Brisa')
  expect(page.player).toMatch(/Mashup/i)
  expect(page.text).toContain('Fila · 2')
  expect(page.names.some(name => name.includes('Tocar Voz de Maré'))).toBe(false)

  const mashupPlaying: RoomState = {
    ...playing.state,
    suggestion: undefined,
    playback: {
      state: 'playing',
      song: { id: 'm0', name: 'Voz de Maré com a base de Brisa', seconds: 20 },
      position: 5,
      bridge: { voice: 'Maré', base: 'Brisa' },
    },
    queue: [{ ...brisa, transition: undefined, transitionBlocked: 'O mashup liga as duas músicas sem troca.' }, lume],
  }
  const now = show(mashupPlaying)
  expect(now.player).toMatch(/Mashup/i)
  expect(now.player).toContain('Maré')
  expect(now.player).toContain('Brisa')
  expect(now.player).toContain('A seguir Brisa · Lia Vale')
})

// Criterion 4: the transition from the playing song to the next can be seen and edited from "A seguir", or shows why not.
it('shows and edits the transition from the playing song to the next in "A seguir", or explains why it cannot change', () => {
  const calm: RoomState = { ...playing.state, suggestion: undefined }
  const page = show(calm)
  const inPlayer = playerHtml(page.html)
  expect(inPlayer).toContain('suave · 8 s')
  const playerButtons = page.buttons.filter(({ name }) => /Transição.*Brisa/.test(name))
  // Both "A seguir" and the queue row can open the transition, or "A seguir" has its own button targeting brisa.
  expect(inPlayer).toContain('<button')
  expect(playerButtons.length).toBeGreaterThanOrEqual(2)
  const actions: unknown[] = []
  expect(playerButtons[0].props['aria-expanded']).toBe(false)
  // Clicking the button inside the player asks for editTransition on brisa.
  const firstClick = (() => {
    const sent: unknown[] = []
    const check = show(calm)
    const btn = check.buttons.find(({ name }) => /Transição.*Brisa/.test(name))!
    btn.props.onClick?.({})
    sent.push(...check.asked())
    return sent
  })()
  expect(firstClick).toEqual([{ type: 'editTransition', songId: 'brisa' }])
  void actions

  const opened = show(editing.state)
  const openBtn = opened.buttons.find(({ name }) => /Transição.*Brisa/.test(name))!
  expect(openBtn.props['aria-expanded']).toBe(true)

  const late = 'Não vai dar tempo de mudar a transição.'
  const tooLate = show({
    ...calm,
    queue: [{ ...brisa, transition: undefined, transitionBlocked: late }, lume, pulso],
  })
  expect(playerHtml(tooLate.html)).toContain(late)
})

// Criterion 5: editor offers Mashup when the pair fits, blocks it with reason when not, and shows it active for a bridge.
it('offers Mashup in the transition editor when the pair fits, blocks it with reason when not, and handles an active bridge', () => {
  const { editor } = editing.state
  const radios = (state: RoomState) => show(state).buttons.filter(({ props }) => props.role === 'radio')

  const fits: RoomState = {
    ...editing.state,
    editor: { ...editor, mashup: { voiceId: 'mare', reason: 'Mesmo ritmo e tom.' } },
  }
  const fitChoice = radios(fits).find(({ name }) => name === 'Mashup')
  expect(fitChoice).toBeDefined()
  expect(fitChoice!.props['aria-disabled']).toBeFalsy()
  expect(fitChoice!.props['data-tip']).toContain('Mesmo ritmo e tom.')

  const blocked: RoomState = {
    ...editing.state,
    editor: { ...editor, mashup: { voiceId: 'mare', blocked: 'Os tons não combinam.' } },
  }
  const blockedChoice = radios(blocked).find(({ name }) => name === 'Mashup')
  expect(blockedChoice).toBeDefined()
  expect(blockedChoice!.props['aria-disabled']).toBe(true)
  expect(blockedChoice!.props['data-tip']).toContain('Os tons não combinam.')

  const active: RoomState = {
    ...editing.state,
    editor: { ...editor, mashup: { voiceId: 'mare', bridgeId: 'm0' } },
  }
  const activeChoice = radios(active).find(({ name }) => name === 'Mashup')
  expect(activeChoice).toBeDefined()
  expect(activeChoice!.props['aria-checked']).toBe(true)
  expect(show(active).click('Aplicar')).toEqual([{ type: 'cancelTransition' }])
})

// Criterion 6: moving a song across a bridge lands in the exact visual place.
it('moves songs by keyboard and pointer to the visual place across a bridge', () => {
  const { queue } = bridgedQueue
  // Visual list is [brisa (1), lume (2), pulso (3)]; m1 bridges brisa -> lume.
  const fromPulso = startMove(queue, 'pulso')
  const up = moveKey({ key: 'ArrowUp' }, fromPulso, queue)
  expect(up?.say).toBe('Pulso, posição 2 de 3.')
  const confirmed = moveKey({ key: 'Enter' }, up!.move!, queue)
  expect(confirmed?.action).toEqual({ type: 'moveSong', songId: 'pulso', afterId: 'brisa' })

  // Dropping pulso at visual index 2 (after lume) must use afterId = 'lume', not 'm1'.
  expect(moveTo(queue, 'pulso', 2)).toEqual({ songId: 'pulso', afterId: 'lume' })
  // Dropping brisa at visual index 1 (after lume) must use afterId = 'lume'.
  expect(moveTo(queue, 'brisa', 1)).toEqual({ songId: 'brisa', afterId: 'lume' })
  // Confirming lume without moving is a no-op even though raw queue has m1 before it.
  expect(moveKey({ key: 'Enter' }, startMove(queue, 'lume'), queue)?.action).toBeUndefined()
})

describeConnection()

function describeConnection() {
  beforeEach(() => {
    vi.useFakeTimers()
    vi.stubGlobal('document', Object.assign(new EventTarget(), { visibilityState: 'visible' }))
  })
  afterEach(() => {
    vi.useRealTimers()
    vi.unstubAllGlobals()
  })

  it('passes bridge and editor mashup fields from the engine contract to RoomState', async () => {
    const status: RoomStatus = {
      revision: 1,
      blocked: {},
      playback: {
        state: 'playing',
        song: { id: 'm0', name: 'Voz de Maré com a base de Brisa', seconds: 20 },
        startSample: 0,
        endSample: 20 * 48000,
        changeSample: 20 * 48000,
        sound: { mediaId: 'mm', startSample: 0, sourceOffsetSamples: 0, speed: 1, volume: [[0, 0]] },
        bridge: { voice: 'Maré', base: 'Brisa' },
      },
      queue: [
        { id: 's1', name: 'Brisa', ready: true },
        { id: 'm1', name: 'Voz de Brisa com a base de Lume', ready: true, bridge: { voice: 'Brisa', base: 'Lume' } },
        { id: 's2', name: 'Lume', ready: true },
      ],
      notices: [],
      editor: {
        id: 'e1',
        songId: 's2',
        from: 'Brisa',
        transition: { type: 'crossfade', beats: 16, seconds: 8 },
        choices: {
          cut: { durations: [] },
          fade: { durations: [] },
          crossfade: { durations: [{ beats: 16, seconds: 8 }], usual: 16 },
          bassSwap: { durations: [] },
        },
        mashup: { voiceId: 's1', bridgeId: 'm1' },
        orderWaits: true,
      },
    }
    const room = createRoom({
      async send() {
        return JSON.stringify({ ok: true, revision: 0, canUndo: false, canRedo: false, room: status })
      },
      listen: () => () => {},
    } as Transport)
    const leave = room.subscribe(() => {})
    await vi.advanceTimersByTimeAsync(1)
    expect(room.state()?.playback?.bridge).toEqual({ voice: 'Maré', base: 'Brisa' })
    expect(room.state()?.queue[1].bridge).toEqual({ voice: 'Brisa', base: 'Lume' })
    expect(room.state()?.editor?.mashup).toEqual({ voiceId: 's1', bridgeId: 'm1' })
    leave()
  })
}
