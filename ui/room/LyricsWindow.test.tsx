import { renderToStaticMarkup } from 'react-dom/server'
import { expect, it } from 'vitest'
import { LyricsHeader, type LiveLyricsState } from './LyricsWindow'

const left = { id: 'a', name: 'Maré', artist: 'Nina Sul', color: 'orange' }
const right = { id: 'b', name: 'Lume', artist: 'Caio Luz', color: 'blue' }
const header = (live: LiveLyricsState) => renderToStaticMarkup(<LyricsHeader live={live} send={() => {}} />)

it('identifies both songs once and keeps playback controls available without artwork', () => {
  const html = header({ left, right, playing: true })
  expect(html.match(/Maré/g)).toHaveLength(1)
  expect(html).toMatch(/Tocando.*Maré.*Nina Sul.*A seguir.*Lume.*Caio Luz/)
  for (const action of ['Voltar ao começo', 'Pausar', 'Próxima'])
    expect(html).toContain(`aria-label="${action}"`)
  const paused = header({ left, playing: false })
  expect(paused).toContain('Em pausa')
  expect(paused).toContain('aria-label="Tocar"')
  expect(paused).not.toContain('A seguir')
})

it('distinguishes a transition from a voice and backing track', () => {
  expect(header({ left, right, barNext: right })).toContain('Entrando')
  const mashup = { voice: left, base: right, voiceStart: 30, voiceEnd: 45 }
  expect(header({ left, right, mashup })).toMatch(/Voz.*Maré.*Base.*Lume/)
})
