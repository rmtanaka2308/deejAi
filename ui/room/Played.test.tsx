import { expect, it } from 'vitest'
import { scenes } from './scenes'
import { show } from './testing'

// The songs that already played (#213). What needs a real page is in selfTest/testPlayed.ts.

const { played, last, first } = scenes

const back = (song: string) => `Colocar ${song} na fila de novo`

it('leaves the songs that played at the end, below a line, each with a button to go back to the queue', () => {
  const page = show(played.state), alone = show({ ...played.state, played: undefined })
  // The most recent is the last one, and the number counts only what comes next.
  expect(page.text).toMatch(/Fila · 3 .*Brisa.*Lume.*Pulso.*Já tocaram.*Cais · Rui Mar.*03:20.*Vento.*Farol/)
  expect(page.html.match(/<li[ >]/g)).toHaveLength(6)
  // The button is all that Tab finds there.
  expect(page.names).toEqual([...alone.names, back('Cais'), back('Vento'), back('Farol')])
  expect(page.html.match(/tabindex="0"/g)).toEqual(alone.html.match(/tabindex="0"/g))
})

it('shows the line only when some song played, also when nothing comes next', () => {
  for (const state of [first.state, { ...first.state, played: [] }]) expect(show(state).text).not.toContain('Já tocaram')
  expect(show(last.state).text).toMatch(/Fila · 0 .*A fila está vazia\. Adicione músicas.*Já tocaram.*Cais.*Vento.*Farol/)
})

it('asks to put back the song of the card, also with nothing in the queue or with the same name twice', () => {
  for (const { state } of [played, last]) {
    const page = show(state)
    expect(page.click(back('Cais'))).toEqual([{ type: 'requeueSong', songId: 'cais' }])
    expect(page.button(back('Cais')).props['data-tip']).toBe('Colocar na fila de novo')
  }
  const songs = played.state.played!
  const page = show({ ...played.state, played: [...songs, { ...songs[0], id: 'again' }] })
  for (const { name, props } of page.buttons) if (name === back('Cais')) props.onClick({})
  expect(page.asked()).toEqual(['cais', 'again'].map(songId => ({ type: 'requeueSong', songId })))
})

it('says why a song cannot go back now, and asks for nothing', () => {
  const [cais, ...others] = played.state.played!, reason = 'Por enquanto, a fila aceita até 100 músicas.'
  const page = show({ ...played.state, played: [{ ...cais, blocked: reason }, ...others] }), name = back('Cais')
  // Still in the Tab order, so the reason can be found.
  expect(page.button(name).props).toMatchObject({ 'aria-disabled': true, 'data-tip': reason })
  expect(page.button(name).props.disabled).toBeFalsy()
  expect(page.explanation(name)).toBe(reason)
  expect(page.click(name)).toEqual([])
  expect(page.click(back('Vento'))).toHaveLength(1)
})
