import { expect, it } from 'vitest'
import { scenes } from './scenes'
import type { RoomState } from './state'
import { show } from './testing'

// The buttons drawn as icons (#243). How their names show up is in selfTest/testIcons.ts, which needs a real page.

const project = { name: 'Fim de tarde', unsaved: false }
/** What the app sends today, with a project. */
const calm: RoomState = { ...scenes.first.state, project }
const names = (state: RoomState) => show(state).names

it('has only the buttons that work, in the order of the approved design', () => {
  const player = ['Voltar ao começo', 'Pausar', 'Próxima']
  const queue = ['Adicionar músicas', 'Adicionar pasta', 'Remover Brisa', 'Remover Lume', 'Remover Pulso']
  expect(names(calm)).toEqual(['Projeto', 'Salvar como…', 'Salvar', 'Desfazer', 'Refazer', ...player, ...queue])
  // Opening and starting a project come together (#117).
  expect(names({ ...calm, project: { ...project, opens: true } }))
    .toEqual(['Projeto', 'Novo projeto', 'Salvar como…', 'Abrir projeto', 'Salvar', 'Desfazer', 'Refazer', ...player, ...queue])
  expect(names({ ...calm, project: undefined })).toEqual(['Desfazer', 'Refazer', ...player, ...queue])
})

it('says in the name of Salvar that something is not saved', () => {
  for (const [unsaved, name] of [[false, 'Salvar'], [true, 'Salvar · Alterações sem salvar']] as const)
    expect(show({ ...calm, project: { ...project, unsaved } }).click(name)).toEqual([{ type: 'saveProject' }])
})

it('keeps the name of a blocked icon, and explains it to a screen reader', () => {
  const blocked = { undo: 'Este trecho já tocou. Pause a música para desfazer.', redo: 'Nada para refazer.' }
  const page = show({ ...calm, blocked })
  for (const [name, reason] of [['Desfazer', blocked.undo], ['Refazer', blocked.redo]]) {
    expect(page.button(name).props).toMatchObject({ 'aria-disabled': true })
    expect(page.explanation(name)).toBe(reason)
    expect(page.click(name)).toEqual([])
  }
})

it('shows the transition of a row only when it was chosen', () => {
  const { queue } = scenes.playing.state
  const page = show({ ...calm, queue: [{ ...queue[0] }, { ...queue[1], transition: undefined }] })
  expect(page.text).toContain('Transição · suave · 8 s')
  expect(page.text).not.toContain('automática')
})

it('keeps written the buttons of the empty screen and of the notices', () => {
  const written = (state: RoomState) => show(state).html.replace(/<div[^>]* hidden[^]*?<\/div>/g, '')
    .match(/<button[^>]*>[^]*?<\/button>/g)!.map(button => button.replace(/<svg[^]*?<\/svg>|<[^>]+>/g, '').trim()).filter(Boolean)
  expect(written({ ...scenes.empty.state, project })).toEqual(['+ Adicionar músicas…', 'Adicionar pasta…'])
  expect(written(scenes.error.state)).toEqual(expect.arrayContaining(['Tentar de novo', 'Dispensar']))
  expect(written(scenes.accepted.state)).toContain('Desfazer')
})
