import { renderToStaticMarkup } from 'react-dom/server'
import { expect, test } from 'vitest'
import type { ChatAutoMashup, ChatAutoMode } from '../contract.generated'
import { Automatic, AutoMode } from './AutoMode'

function show(mode: ChatAutoMode, shuffle = false) {
  const control = { mode, connected: true, working: false, act: async () => true, connect() {}, choose() {} }
  return renderToStaticMarkup(<Automatic value={control}><AutoMode shuffle={shuffle} /></Automatic>)
    .replace(/<[^>]+>/g, ' ').replace(/\s+/g, ' ')
}

test('all batches stay in plan order while waiting, only unfinished work counts', () => {
  const statuses: ChatAutoMashup['status'][] = ['ready', 'failed', 'cancelled', 'skipped', 'preparing', 'queued']
  const mashups = statuses.map((status, i) => ({
    status, voiceId: `v${i}`, baseId: `b${i}`, voice: `Voz ${i}`, base: `Base ${i}`,
  }))
  const text = show({ on: true, waiting: 'Aguardando', mashups })
  expect(text).toContain('Aguardando')
  expect(text).toContain('Plano de mashups · 6 no total · Faltam 2 · Preparando 1 · 1 falha')
  expect(text).toContain('A previsão pode mudar')
  let previous = -1
  for (const [i, label] of ['Pronto', 'Falhou', 'Cancelado', 'Pulado', 'Preparando', 'Na fila'].entries()) {
    const index = text.indexOf(`Voz ${i} → sobre a base de Base ${i} ${label}`)
    expect(index).toBeGreaterThan(previous)
    previous = index
  }
  expect(show({ on: false, mashups: mashups.slice(0, 4) })).toContain('Faltam 0')
  expect(show({ on: true, mashups: [] })).not.toContain('Plano de mashups')
})

test('before activation the DJ explains manual changes and what stays protected', () => {
  const text = show({ on: false })
  expect(text).toMatch(/cota.*mudar a ordem.*posições que você escolheu.*transições futuras.*música atual.*transições já iniciadas/)
  expect(text).not.toContain('Plano de mashups')
  expect(show({ on: true }, true)).toContain('mantém a ordem aleatória')
})
