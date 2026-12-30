// Acceptance tests for #554: bridge mashup as a link between songs, next transition from "A seguir",
// and Mashup choice in the transition editor (RF-40, RF-39, RF-07).
import { afterEach, beforeEach, expect, it, vi } from 'vitest'
import type { Transport } from '../commands'
import type { RoomStatus } from '../contract.generated'
import { createRoom } from './connection'
import { announcement, applyDraft, bridgeBlock, moveKey, moveTo, preview, splitsBridge, startMove } from './rules'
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
  const link = page.button(/^Mashup.*Brisa.*Lume/i)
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

// Criterion 2 (#554, #611): closed bridge detail keeps Voz/Base details closed, while offering a direct × button
// beside "Mashup · pronto" to unlink the two songs without accidentally removing either song row.
it('keeps bridge details closed while exposing a direct × button to unlink and blocking row removal', () => {
  const closed = show(bridgedQueue)
  const link = closed.button(/^Mashup.*Brisa.*Lume/i)
  expect(link.props['aria-expanded']).toBe(false)
  expect(closed.heard).not.toMatch(/Voz:/i)
  // Direct × button unlinks only the bridge mashup.
  expect(closed.click('Tirar mashup entre Brisa e Lume')).toEqual([{ type: 'removeSong', songId: 'm1' }])
  // Removing either joined song row directly is blocked while the mashup links them.
  expect(closed.button('Remover Brisa').props['aria-disabled']).toBe(true)
  expect(closed.button('Remover Lume').props['aria-disabled']).toBe(true)
  expect(closed.button('Remover Pulso').props['aria-disabled']).toBeUndefined()
  expect(closed.click('Remover Brisa')).toEqual([])
  expect(closed.click('Remover Lume')).toEqual([])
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
  const playerButtons = page.buttons.filter(({ name }) => /Transição.*Brisa/i.test(name))
  expect(inPlayer).toContain('<button')
  expect(playerButtons.length).toBeGreaterThanOrEqual(2)
  expect(playerButtons[0].props['aria-expanded']).toBe(false)
  // Clicking the button inside the player asks for editTransition on brisa.
  playerButtons[0].props.onClick?.({})
  expect(page.asked()).toEqual([{ type: 'editTransition', songId: 'brisa' }])

  const opened = show(editing.state)
  const openBtn = opened.buttons.find(({ name }) => /Transição.*Brisa/i.test(name))!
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
  const mashupOption = (state: RoomState) => {
    const html = show(state).html.split('class="panel editor')[1]?.split('</section>')[0] ?? ''
    const match = /<option([^>]*value="mashup"[^>]*)>([\s\S]*?)<\/option>/.exec(html)
    return match && {
      disabled: /\bdisabled\b/.test(match[1]),
      selected: /\bselected\b/.test(match[1]),
      label: match[2].trim(),
      html,
    }
  }

  const fits: RoomState = {
    ...editing.state,
    editor: { ...editor, mashup: { voiceId: 'mare', reason: 'Mesmo ritmo e tom.' } },
  }
  const fitChoice = mashupOption(fits)
  expect(fitChoice).not.toBeNull()
  expect(fitChoice!.disabled).toBe(false)

  const blocked: RoomState = {
    ...editing.state,
    editor: { ...editor, mashup: { voiceId: 'mare', blocked: 'Os tons não combinam.' } },
  }
  const blockedChoice = mashupOption(blocked)
  expect(blockedChoice).not.toBeNull()
  expect(blockedChoice!.disabled).toBe(true)
  expect(blockedChoice!.html).toContain('Os tons não combinam.')

  const active: RoomState = {
    ...editing.state,
    editor: { ...editor, mashup: { voiceId: 'mare', bridgeId: 'm0' } },
  }
  const activeChoice = mashupOption(active)
  expect(activeChoice).not.toBeNull()
  expect(activeChoice!.selected).toBe(true)
  expect(show(active).button('Salvar transição').props.disabled).toBe(true)

  // Applying Mashup calls makeMashup; with an active bridge, applying a common transition calls applyTransition.
  expect(applyDraft(fits.editor!, 'mashup')).toEqual({ type: 'makeMashup', voiceId: 'mare', baseId: 'brisa' })
  expect(applyDraft(active.editor!, 'mashup')).toEqual({ type: 'cancelTransition' })
  expect(applyDraft(active.editor!, { type: 'bassSwap', beats: 16, seconds: 8 })).toEqual({
    type: 'applyTransition', songId: 'brisa', transition: { type: 'bassSwap', beats: 16 },
  })
})

// Criterion 6 (#554, #611): mashup-linked songs move as a single block and nothing can be inserted between them.
it('moves mashup-linked songs as a single block and prevents inserting another song between them', () => {
  const { queue } = bridgedQueue
  // Visual list is [brisa (1), lume (2), pulso (3)]; m1 bridges brisa -> lume.
  expect(bridgeBlock(queue, 'brisa').songs.map(s => s.id)).toEqual(['brisa', 'm1', 'lume'])
  expect(bridgeBlock(queue, 'lume').songs.map(s => s.id)).toEqual(['brisa', 'm1', 'lume'])
  expect(splitsBridge(queue, 1)).toBe(true)
  expect(splitsBridge(queue, 0)).toBe(false)
  expect(splitsBridge(queue, 2)).toBe(false)

  // Moving pulso up jumps over the [brisa, m1, lume] block instead of landing between brisa and lume.
  const fromPulso = startMove(queue, 'pulso')
  const up = moveKey({ key: 'ArrowUp' }, fromPulso, queue)
  expect(up?.say).toBe('Pulso, posição 1 de 3.')
  const confirmed = moveKey({ key: 'Enter' }, up!.move!, queue)
  expect(confirmed?.action).toEqual({ type: 'moveSong', songId: 'pulso', afterId: undefined })

  // Dropping pulso at visual index 2 (after lume) must use afterId = 'lume', not 'm1'.
  expect(moveTo(queue, 'pulso', 2)).toEqual({ songId: 'pulso', afterId: 'lume' })
  // Moving either brisa or lume moves the whole [brisa, m1, lume] block after pulso.
  const movedBlock = moveTo(queue, 'brisa', 1)
  expect(movedBlock).toEqual({ songId: 'brisa', afterId: 'pulso' })
  expect(preview(queue, movedBlock).songs.map(s => s.id)).toEqual(['pulso', 'brisa', 'm1', 'lume'])
  expect(preview(queue, moveTo(queue, 'lume', 1)).songs.map(s => s.id)).toEqual(['pulso', 'brisa', 'm1', 'lume'])
  // Confirming lume without moving is a no-op even though raw queue has m1 before it.
  expect(moveKey({ key: 'Enter' }, startMove(queue, 'lume'), queue)?.action).toBeUndefined()
})

// Acceptance tests for #593 (P0 RF-40): clear and accessible states for preparing (with cancel), ready, playing, and failed,
// including "A seguir" and the queue without duplicate cards, using only real contract state (no name matching).
it('shows active mashup preparation with progress and cancel separately from "A seguir", without duplicating queue cards', () => {
  for (const [state, step, percent] of [
    [scenes.downloading.state, 'Baixando o modelo · 84 MB', 42],
    [scenes.separating.state, 'Separando as músicas', 42],
    [scenes.building.state, 'Montando o mashup', 93],
  ] as const) {
    const page = show(state)
    const inPlayer = playerHtml(page.html)
    // Uses real pair names from MashupWork (Maré/Lume), even though next song in queue is Brisa.
    expect(inPlayer.indexOf('class="mashup-task"')).toBeGreaterThan(inPlayer.indexOf('class="progress"'))
    expect(page.player).toContain(`Mashup · ${step}`)
    expect(page.player).toContain('Voz de Maré com a base de Lume')
    expect(page.player).toContain(`${percent}%`)
    expect(inPlayer).toMatch(new RegExp(`<progress[^>]*value="${percent}"[^>]*max="100"`))
    expect(page.click('Cancelar mashup: Voz de Maré com a base de Lume')).toEqual([{ type: 'cancelMashup' }])
    // Queue keeps the single existing MashupProgress Cancelar button and no duplicate song row.
    expect(page.click('Cancelar')).toEqual([{ type: 'cancelMashup' }])
    const songRows = page.html.match(/<li[^>]*data-song="[^"]*"/g) ?? []
    expect(songRows).toHaveLength(3)
    expect(page.text).toContain('Fila · 3')
    // Single live region invariant.
    expect(page.html.match(/aria-live|role="(status|alert)"/g)).toHaveLength(1)
  }

  // When a bridge is already ready in "A seguir" AND another mashup is being made, both real states appear.
  const both: RoomState = {
    ...scenes.bridgeNext.state,
    mashup: { kind: 'making', voice: 'Brisa', base: 'Lume', step: 'separating', progress: 0.55 },
  }
  const page = show(both)
  expect(page.player).toContain('Mashup · pronto')
  expect(page.player).toContain('Mashup · Separando as músicas')
  expect(page.player).toContain('Voz de Brisa com a base de Lume')
  expect(page.player).toContain('55%')
  expect(page.click('Cancelar mashup: Voz de Brisa com a base de Lume')).toEqual([{ type: 'cancelMashup' }])
  expect(page.text).toContain('Fila · 3')
})

it('shows ready and preparing bridge states visibly in "A seguir" and in the queue without duplicate rows', () => {
  const readyInNext = show(scenes.bridgeNext.state)
  expect(readyInNext.player).toContain('Mashup · pronto')
  expect(readyInNext.button(/Mashup pronto entre Maré e Brisa/i).props['data-tip'])
    .toBe('Mashup pronto: voz de Maré sobre a base de Brisa')
  // Bridge at queue[0] stays out of queue rows so it is never duplicated.
  expect(readyInNext.html.match(/<li[^>]*data-song="[^"]*"/g) ?? []).toHaveLength(3)
  expect(readyInNext.html).not.toContain('class="bridge-link"')

  const readyInQueue = show(bridgedQueue)
  expect(readyInQueue.text).toContain('Mashup · pronto')
  expect(readyInQueue.button(/Mashup pronto entre Brisa e Lume/i).props['data-tip'])
    .toBe('Mashup pronto: voz de Brisa sobre a base de Lume')
  expect(readyInQueue.html.match(/<li[^>]*data-song="[^"]*"/g) ?? []).toHaveLength(3)

  // Preparing bridge (ready: false) reflects real reading progress when available.
  const readingBridge: RoomState = {
    ...scenes.bridgeNext.state,
    queue: [
      { ...scenes.bridgeNext.state.queue[0], ready: false, reading: { progress: 0.65 } },
      ...scenes.bridgeNext.state.queue.slice(1),
    ],
  }
  const preparingNext = show(readingBridge)
  expect(preparingNext.player).toContain('Mashup · preparando · 65%')
  expect(preparingNext.button(/Mashup preparando entre Maré e Brisa · 65%/i).props['data-tip'])
    .toBe('Mashup preparando: voz de Maré sobre a base de Brisa · 65%')

  const preparingInQueue: RoomState = {
    ...bridgedQueue,
    queue: [
      brisa,
      { ...bridgeSong, ready: false, reading: {} },
      ...bridgedQueue.queue.slice(2),
    ],
  }
  expect(show(preparingInQueue).text).toContain('Mashup · preparando')
  expect(show(preparingInQueue).button(/Mashup preparando entre Brisa e Lume/i)).toBeDefined()
})

it('shows clear playing, paused, stopped and mixing states when a bridge mashup is in the player', () => {
  const { bridgePlaying } = scenes
  expect(show(bridgePlaying.state).player).toContain('Mashup · tocando')
  expect(show({ ...bridgePlaying.state, playback: { ...bridgePlaying.state.playback, state: 'paused' } }).player)
    .toContain('Mashup · em pausa')
  expect(show({ ...bridgePlaying.state, playback: { ...bridgePlaying.state.playback, state: 'stopped', position: 0 } }).player)
    .toContain('Mashup · pronto')
  const mixingOut: RoomState = {
    ...bridgePlaying.state,
    playback: {
      ...bridgePlaying.state.playback,
      mix: { to: lume, transition: { type: 'crossfade', beats: 16, seconds: 8 }, elapsed: 2, total: 8 },
    },
  }
  expect(show(mixingOut).player).toContain('Mashup · trocando')
  expect(show({ ...mixingOut, playback: { ...mixingOut.playback!, state: 'paused' } }).player)
    .toContain('Mashup · em pausa')
})

it('surfaces mashup failure through notices with retry and dismiss, without phantom cards', () => {
  const failed = show(scenes.mashupFailed.state)
  expect(failed.text).toContain('Não foi possível separar as músicas.')
  expect(failed.click('Tentar de novo')).toEqual([{ type: 'retryNotice', noticeId: 'mashup' }])
  expect(failed.click('Dispensar')).toEqual([{ type: 'dismissNotice', noticeId: 'mashup' }])
  expect(announcement(scenes.separating.state, scenes.mashupFailed.state)).toContain('Não foi possível separar as músicas.')
  expect(failed.player).not.toMatch(/Mashup/i)
  expect(failed.html.match(/<li[^>]*data-song="[^"]*"/g) ?? []).toHaveLength(3)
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
