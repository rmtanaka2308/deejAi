import { build } from 'vite'
import { expect, it } from 'vitest'
import { announcement, moveKey, screenKey, type Move } from './rules'
import { manySongs, scenes } from './scenes'
import type { RoomState } from './state'
import { show, text } from './testing'

// Vitest replaces imported CSS with nothing, even with ?raw, so read the files. The cast avoids needing Node types.
const { readFileSync } = await import('node:fs' as string)
const css: string = readFileSync('room/room.css', 'utf8')
const tokens: string = readFileSync('../docs/design/tokens.css', 'utf8')

const { playing, empty, preparing, mixing, error, refused } = scenes

// Part 1 of F1-10: playback and queue.

it.each([
  ['playing', ['Sala', 'Projeto', 'Fim de tarde', 'Desfazer', 'Refazer', 'Tocando agora', 'Maré',
    'Nina Sul · 120 BPM', 'A seguir', 'Brisa · Lia Vale', 'Voltar ao começo', 'Pausar', 'Próxima', '02:24', '04:00',
    'Fila · 3', 'Ordem automática', 'Adicionar músicas', 'Adicionar pasta',
    '01', 'Brisa', '03:52', 'Transição · suave · 8 s', '03', 'Pulso', '03:28', 'Remover']],
  ['empty', ['Projeto novo', 'Comece com suas músicas',
    'Arraste arquivos ou uma pasta para cá. A Sala escolhe a ordem e mistura as músicas.',
    'Adicionar músicas…', 'Adicionar pasta…']],
  ['preparing', ['Preparando 2 de 4 músicas…',
    'Estamos lendo os arquivos. Maré já pode tocar.', 'Tocar', 'Fila · 3']],
  ['mixing', ['Trocando · faltam 6 segundos', 'Maré → Lume', 'Nina Sul → Caio Luz',
    'Troca de graves · 16 segundos', '00:10', '00:16', 'Pausar', 'Fila · 2']],
  ['error', ['Retiramos Farol.wav da fila porque o arquivo não abriu. Maré continua tocando.',
    'Tentar de novo', 'Dispensar', 'Tocando agora']],
] as const)('shows the approved content of the scene: %s', (scene, contents) => {
  const page = show(scenes[scene].state)
  for (const content of contents) expect(page.heard).toContain(content)
  // Votes left phase 1 and the chat belongs to F1-25.
  for (const gone of ['Gostei', 'Avaliar', 'aprendeu', 'Assistente', 'Codex', 'Configurar'])
    expect(page.heard).not.toContain(gone)
  if (scene === 'empty') expect(page.heard).not.toMatch(/Tocar|Pausar|Fila/)
})

it('writes little in the player, and tells the rest to who hears the screen', () => {
  const { playback } = playing.state, song = 'Maré Nina Sul · 120 BPM A seguir Brisa · Lia Vale'
  const noSound = 'Nenhuma saída de som foi encontrada. Conecte fones ou caixas de som e tente de novo.'
  const cases: [RoomState, string, string[]][] = [
    [playing.state, song + ' 02:24 04:00', ['Tocando agora']],
    [{ ...playing.state, playback: { ...playback!, state: 'paused' } }, song + ' 02:24 04:00', ['Em pausa']],
    // The change is about to start, and what waits for it says so only when asked.
    [refused.state, song + ' 02:24 04:00', ['Tocando agora']],
    [mixing.state, 'Maré → Lume Nina Sul → Caio Luz 00:10 00:16',
      ['Trocando · faltam 6 segundos', 'Troca de graves · 16 segundos']],
    [preparing.state, 'Preparando 2 de 4 músicas…', ['Estamos lendo os arquivos. Maré já pode tocar.']],
    // Without this one, the person could not know what to do.
    [{ ...playing.state, playback: { ...playback!, state: 'stopped', position: 0 }, blocked: { play: noSound } },
      `Maré Nina Sul · 120 BPM ${noSound} A seguir Brisa · Lia Vale 00:00 04:00`, ['Tudo pronto para tocar']],
  ]
  for (const [state, seen, heard] of cases) {
    const page = show(state)
    expect(page.player).toBe(seen)
    for (const words of heard) expect(page.text).toContain(words)
  }
})

it('shows under the pointer the name of each button of the player, or why it waits', () => {
  const tip = (state: RoomState, name: string) => show(state).button(name).props['data-tip']
  for (const name of ['Voltar ao começo', 'Pausar', 'Próxima']) expect(tip(playing.state, name)).toBe(name)
  const waiting = 'Espere a troca terminar para avançar ou voltar.'
  const during: RoomState = { ...mixing.state, blocked: { next: 'A troca já começou.' } }
  const cases: [RoomState, string, string][] = [
    [refused.state, 'Próxima', 'A troca começa em instantes.'], [refused.state, 'Voltar ao começo', waiting],
    [during, 'Próxima', 'A troca já começou.'], [during, 'Voltar ao começo', waiting],
  ]
  for (const [state, name, reason] of cases) {
    expect(tip(state, name)).toBe(reason)
    expect(show(state).explanation(name)).toBe(reason)
    expect(show(state).slider!.props['data-tip']).toBe(waiting)
    expect(show(state).slider!.explanation).toBe(waiting)
  }
  expect(show(playing.state).slider!.props['data-tip']).toBeUndefined()
})

it('goes back to the start of the song that plays, when the bar could go there too', () => {
  const back = 'Voltar ao começo', { playback } = playing.state
  const at = (change: Partial<RoomState['playback']>): RoomState => ({ ...playing.state, playback: { ...playback!, ...change } })
  const start = { type: 'seek', songId: 'mare', seconds: 0 }
  expect(show(playing.state).click(back)).toEqual([start])
  // The engine refuses Próxima in a pause and in the last song, and neither matters here.
  for (const next of ['Toque a música para poder ir para a próxima.', 'Não há outra música na fila.'])
    expect(show({ ...at({ state: 'paused' }), blocked: { next } }).click(back)).toEqual([start])
  for (const state of [mixing.state, refused.state, at({ state: 'stopped', position: 0 })]) {
    expect(show(state).button(back).props).toMatchObject({ 'aria-disabled': true })
    expect(show(state).click(back)).toEqual([])
  }
  expect(show(at({ state: 'stopped', position: 0 })).explanation(back)).toBe('Toque a música para poder voltar ao começo.')
  // As Próxima, it is only there with a song in the player.
  for (const name of [back, 'Próxima']) expect(show(preparing.state).heard).not.toContain(name)
})

it('asks for one action per control, and every control has a name', () => {
  const expected: [RoomState, string | RegExp, object][] = [
    [playing.state, 'Novo projeto', { type: 'newProject' }],
    [playing.state, 'Abrir projeto', { type: 'openProject' }],
    [playing.state, 'Salvar', { type: 'saveProject' }],
    [playing.state, 'Salvar como…', { type: 'saveProjectAs' }],
    [playing.state, 'Desfazer', { type: 'undo' }],
    [playing.state, 'Refazer', { type: 'redo' }],
    [playing.state, 'Pausar', { type: 'pause' }],
    [playing.state, 'Próxima', { type: 'next' }],
    [playing.state, 'Adicionar músicas', { type: 'addSongs' }],
    [playing.state, 'Adicionar pasta', { type: 'addFolder' }],
    [playing.state, 'Remover Pulso', { type: 'removeSong', songId: 'pulso' }],
    [playing.state, /^Transição.*Brisa/, { type: 'editTransition', songId: 'brisa' }],
    [preparing.state, 'Tocar', { type: 'play' }],
    [empty.state, 'Adicionar músicas…', { type: 'addSongs' }],
    [empty.state, 'Adicionar pasta…', { type: 'addFolder' }],
    [error.state, 'Tentar de novo', { type: 'retryNotice', noticeId: 'farol' }],
    [error.state, 'Dispensar', { type: 'dismissNotice', noticeId: 'farol' }],
  ]
  for (const [state, name, action] of expected) expect(show(state).click(name)).toEqual([action])
  for (const { state } of Object.values(scenes)) {
    const page = show(state)
    expect(page.buttons.length).toBeGreaterThan(0)
    for (const { name } of page.buttons) expect(name).not.toBe('')
  }
})

it('highlights adding songs only while there is nothing else to do', () => {
  expect(show(empty.state).button('Adicionar músicas…').props.className).toBe('primary')
  expect(show(empty.state).button('Adicionar pasta…').props.className).toBeUndefined()
  expect(show(playing.state).button('Adicionar músicas').props.className ?? '').not.toContain('primary')
})

it('explains beside the control what cannot happen now, and asks for nothing', () => {
  const silent = 'Nenhuma saída de som foi encontrada. Conecte fones ou caixas de som e tente de novo.'
  const waiting = 'A primeira música ainda está sendo preparada.'
  const cases: [RoomState, string | RegExp, string][] = [
    [refused.state, 'Desfazer', 'Este trecho já tocou. Pause a música para desfazer.'],
    [refused.state, 'Próxima', 'A troca começa em instantes.'],
    [refused.state, 'Remover Brisa', 'A troca para esta música já vai começar.'],
    [refused.state, /^Transição.*Brisa/, 'A troca para esta música já vai começar.'],
    [{ ...preparing.state, blocked: { play: silent } }, 'Tocar', silent],
    [{ ...preparing.state, playback: undefined, blocked: { play: waiting } }, 'Tocar', waiting],
  ]
  for (const [state, name, reason] of cases) {
    const page = show(state)
    expect(page.text).toContain(reason)
    // aria-disabled keeps the control reachable by Tab, so the reason can be found without a mouse.
    expect(page.button(name).props).toMatchObject({ 'aria-disabled': true })
    expect(page.button(name).props.disabled).toBeFalsy()
    expect(page.explanation(name)).toBe(reason)
    expect(page.click(name)).toEqual([])
  }
  expect(show(refused.state).click('Remover Lume')).toHaveLength(1)
})

it('moves a song with the arrows, confirms with Enter and gives up with Esc', () => {
  const { queue } = playing.state
  const press = (keys: string[], from: Move, songs = queue) => keys.reduce(
    (step, key) => moveKey({ key }, step.move!, songs) ?? step, { move: from } as ReturnType<typeof moveKey> & object)
  const pulso = { songId: 'pulso', afterId: 'lume' }

  expect(press(['ArrowUp'], pulso)).toEqual({ move: { songId: 'pulso', afterId: 'brisa' }, say: 'Pulso, posição 2 de 3.' })
  expect(press(['ArrowUp', 'Enter'], pulso)).toEqual({
    action: { type: 'moveSong', songId: 'pulso', afterId: 'brisa' }, say: 'Pulso ficou na posição 2.' })
  // Past the first place there is nowhere to go.
  expect(press(['ArrowUp', 'ArrowUp', 'ArrowUp', 'Enter'], pulso).action).toEqual({ type: 'moveSong', songId: 'pulso' })
  expect(press(['ArrowUp', 'Escape'], pulso)).toEqual({ say: 'Pulso voltou para a posição 3.' })
  // The same place is not an edit.
  expect(press(['ArrowUp', 'ArrowDown', 'Enter'], pulso).action).toBeUndefined()
  expect(moveKey({ key: 'a' }, pulso, queue)).toBeUndefined()
  // Nothing goes before a song whose transition is about to start.
  expect(press(['ArrowUp', 'ArrowUp', 'Enter'], pulso, refused.state.queue).action)
    .toEqual({ type: 'moveSong', songId: 'pulso', afterId: 'brisa' })
})

it('takes a song by its row, which Tab reaches, without a button for that', () => {
  const rows = (state: RoomState) => show(state).html.match(/<li[^>]*>/g)!
  const described = (state: RoomState, row: string) =>
    text(show(state).html.split(`id="${/aria-describedby="([^"]*)"/.exec(row)![1]}"`)[1].replace(/^[^>]*>/, '').split('</')[0])
  for (const state of [playing.state, refused.state]) {
    expect(show(state).text).not.toContain('Mover')
    expect(rows(state)).toHaveLength(3)
    for (const [i, row] of rows(state).entries()) {
      expect(row).toContain('tabindex="0"')
      expect(row).toContain(`aria-label="${state.queue[i].name}"`)
      expect(described(state, row)).toBe(state.queue[i].blocked ?? 'Enter para mover.')
    }
  }
})

it('plays and pauses with Space outside the controls', () => {
  const space = { key: ' ' }
  const paused: RoomState = { ...playing.state, playback: { ...playing.state.playback!, state: 'paused' } }
  expect(screenKey(space, false, playing.state)).toEqual({ type: 'pause' })
  expect(screenKey(space, false, paused)).toEqual({ type: 'play' })
  expect(show(paused).click('Tocar')).toEqual([{ type: 'play' }])
  expect(screenKey(space, true, playing.state)).toBeUndefined()
  expect(screenKey({ ...space, repeat: true }, false, playing.state)).toBeUndefined()
  expect(screenKey(space, false, { ...paused, blocked: { play: 'Sem som.' } })).toBeUndefined()
  expect(screenKey(space, false, empty.state)).toBeUndefined()
  expect(screenKey({ key: 'z', ctrlKey: true }, false, playing.state)).toEqual({ type: 'undo' })
  expect(screenKey({ key: 'y', ctrlKey: true }, false, playing.state)).toEqual({ type: 'redo' })
  expect(screenKey({ key: 'z', ctrlKey: true }, false, refused.state)).toBeUndefined()
})

it('offers the point of the song as a slider, which waits while the songs change', () => {
  const sliders = (state: RoomState) => show(state).html.match(/<[^>]*role="slider"[^>]*>/g) ?? []
  const waiting = 'Espere a troca terminar para avançar ou voltar.'
  expect(sliders(playing.state)).toHaveLength(1)
  // It ends 5 s before the song, or a jump to the end would skip the change or stop the music at once.
  for (const part of ['aria-label="Ponto da música"', 'tabindex="0"', 'aria-valuemin="0"', 'aria-valuemax="235"',
    'aria-valuenow="144"', 'aria-valuetext="2 minutos e 24 segundos de 4 minutos"'])
    expect(sliders(playing.state)[0]).toContain(part)
  expect(show(playing.state).text).not.toContain(waiting)
  // The next song covers the rest of the file, so a point there would belong to it.
  const sooner = { ...playing.state, playback: { ...playing.state.playback!, length: 150 } }
  for (const part of ['aria-valuemax="145"', 'aria-valuetext="2 minutos e 24 segundos de 2 minutos e 30 segundos"'])
    expect(sliders(sooner)[0]).toContain(part)
  for (const time of ['02:24', '02:30']) expect(show(sooner).text).toContain(time)
  // On the beat, the songs may meet long before the end of this one.
  const onBeat = { ...sooner, playback: { ...sooner.playback, change: 142 } }
  expect(sliders(onBeat)[0]).toContain('aria-valuemax="140"')
  // During a change, and when it is about to start.
  for (const { state } of [mixing, refused]) {
    expect(sliders(state)[0]).toContain('aria-disabled="true"')
    expect(show(state).text).toContain(waiting)
  }
  expect(sliders(preparing.state)).toEqual([])
})

it('shows how much of each song was read as a ring, without saying each step aloud', () => {
  const [brisa, lume, pulso] = playing.state.queue
  const reading = (progress?: number): RoomState =>
    ({ ...playing.state, queue: [brisa, { ...lume, ready: false, reading: { progress } }, { ...pulso, ready: false }] })
  const rings = (state: RoomState) => show(state).html.match(/(?<=aria-label=")Preparando[^"]*/g) ?? []
  // The last one waits for its turn.
  expect(rings(reading(0.4))).toEqual(['Preparando, 40%', 'Preparando'])
  expect(rings(reading(0))).toEqual(['Preparando, 0%', 'Preparando'])
  // Without the length of the file nobody knows how much is left, but it does not look like the one that waits.
  expect(rings(reading())).toEqual(['Preparando', 'Preparando'])
  const drawings = show(reading()).html.match(/<svg[^>]*aria-label="Preparando"[^]*?<\/svg>/g)
  expect(drawings).toHaveLength(2)
  expect(drawings![0]).not.toBe(drawings![1])
  expect(rings(playing.state)).toEqual([])
  expect(show(reading(0.4)).text).not.toContain('Preparando')
  expect(announcement(reading(0.4), reading(0.5))).toBe('')
})

it('says each change of state aloud, but not each second', () => {
  const { state } = playing
  const at = (change: Partial<NonNullable<RoomState['playback']>>, from: RoomState = state): RoomState =>
    ({ ...from, playback: { ...from.playback!, ...change } })
  expect(announcement(state, at({ position: 145 }))).toBe('')
  expect(announcement(mixing.state, at({ mix: { ...mixing.state.playback.mix, elapsed: 11 } }, mixing.state))).toBe('')
  expect(announcement(state, at({ state: 'paused' }))).toContain('Em pausa')
  expect(announcement(at({ state: 'paused' }), state)).toContain('Tocando Maré')
  expect(announcement(state, mixing.state)).toContain('Trocando de Maré para Lume')
  expect(announcement(mixing.state, at({ song: { id: 'lume', name: 'Lume' }, mix: undefined }))).toContain('Tocando Lume')
  expect(announcement(state, error.state)).toContain('Retiramos Farol.wav da fila')
  expect(announcement(error.state, error.state)).toBe('')
  expect(announcement(state, refused.state)).toContain('Este trecho já tocou. Pause a música para desfazer.')
  // One region says everything, without taking the focus, and starts quiet.
  expect(show(error.state).html.match(/aria-live|role="(status|alert)"/g)).toHaveLength(1)
})

it.each([1, 10, 100])('keeps whole names and all controls with %i songs', count => {
  const { queue } = manySongs(count, true)
  const page = show(manySongs(count, true))
  expect(page.text).toContain('Fila · ' + count)
  for (const { name } of [queue[0], queue[count - 1]]) {
    expect(page.text).toContain(name)
    page.button('Remover ' + name)
  }
  // The project owner's name for the fade, with the length of the whole passage.
  if (count > 1) expect(page.text).toContain('Transição · subida · 3 s')
  expect(page.html.match(/<li[ >]/g)).toHaveLength(count)
  expect(css).not.toMatch(/ellipsis|line-clamp/)
})

it('hides each part that the state does not bring', () => {
  const { first, firstEmpty } = scenes
  const page = show(first.state)
  for (const content of ['Sala', 'Tocando agora', 'Fila · 3']) expect(page.text).toContain(content)
  for (const name of ['Desfazer', 'Refazer', 'Adicionar pasta', 'Remover Brisa']) page.button(name)
  expect([page.text, ...page.names].join()).not.toMatch(/projeto|salv|sugest|ordem automática/i)
  const start = show(firstEmpty.state), nothing = [start.text, ...start.names].join()
  expect(nothing).toContain('Arraste arquivos ou uma pasta para cá. A Sala mistura as músicas.')
  expect(nothing).not.toMatch(/projeto|ordem/i)
  // One part does not depend on another.
  expect(show({ ...first.state, automaticOrder: true }).text).toMatch(/Ordem automática(?!.*sugestões)/)
})

it('says that files are being dragged in, and is marked while the state says so', () => {
  const page = show(playing.state)
  expect(page.dragIn(['text/plain'])).toEqual([])
  expect(page.dragIn(['Files'])).toEqual([{ type: 'addDragged' }])
  const marked = /^<div class="[^"]*\bdropping\b/
  expect(page.html).not.toMatch(marked)
  expect(show({ ...playing.state, dropping: true }).html).toMatch(marked)
})

it('takes colors, spaces and sizes from the tokens only', () => {
  const used = [...css.matchAll(/var\((--[\w-]+)/g)].map(m => m[1])
  expect(used.length).toBeGreaterThan(20)
  for (const name of new Set(used)) expect(tokens).toContain(name + ':')
  const rules = css.replace(/\/\*[^]*?\*\//g, '').replace(/@media[^{]+/g, '')
  expect(rules).not.toMatch(/#[\da-f]{3,8}\b|rgb|hsl|oklch/i)
  // Being the last one says nothing about a song, so its row looks like the others.
  expect(rules.match(/:(?:last|first|nth)-\w+/g) ?? []).toEqual([])
  // Lines may be 1, 2 or 4 px thick, as in the prototype. Everything else has a token.
  expect(rules.match(/(?<![\w-])(?!(?:1|2|4)px)[\d.]*[1-9][\d.]*(?:px|r?em)\b/g) ?? []).toEqual([])
})

it('leaves the scenes and the icons nobody uses out of the app', async () => {
  const result = await build({ logLevel: 'silent', build: { write: false } })
  const files = [result].flat().flatMap(r => 'output' in r ? r.output : [])
  const bundle = files.map(f => f.type === 'chunk' ? f.code : String(f.source)).join('')
  expect(bundle).toContain('Comece com suas músicas')
  expect(bundle).not.toContain('Nina Sul')
  // The library has thousands of icons, and each one carries its own name.
  expect(['trash-2', 'alarm-clock-check'].filter(icon => bundle.includes(icon))).toEqual(['trash-2'])
}, 60_000)
