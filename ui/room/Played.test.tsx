import { expect, it } from 'vitest'
import { scenes } from './scenes'
import { show } from './testing'

// The songs that already played (#213). What needs a real page is in selfTest/testPlayed.ts.

const { played, last, first } = scenes

it('leaves the songs that played at the end, below a line, without anything to press', () => {
  const page = show(played.state), alone = show({ ...played.state, played: undefined })
  // The most recent is the last one, and the number counts only what comes next.
  expect(page.text).toMatch(/Fila · 3 .*Brisa.*Lume.*Pulso.*Já tocaram.*Cais · Rui Mar.*03:20.*Vento.*Farol/)
  expect(page.html.match(/<li[ >]/g)).toHaveLength(6)
  expect(page.buttons.map(b => b.name)).toEqual(alone.buttons.map(b => b.name))
  expect(page.html.match(/tabindex="0"/g)).toEqual(alone.html.match(/tabindex="0"/g))
})

it('shows the line only when some song played, also when nothing comes next', () => {
  for (const state of [first.state, { ...first.state, played: [] }]) expect(show(state).text).not.toContain('Já tocaram')
  expect(show(last.state).text).toMatch(/Fila · 0 .*A fila está vazia\. Adicione músicas.*Já tocaram.*Cais.*Vento.*Farol/)
})
