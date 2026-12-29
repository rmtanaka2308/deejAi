// Acceptance tests for #571 (RF-42, RF-39, RF-07):
// Delivery 1 of ADR 0017: stacked waveforms, passage window, bar grid and current-type curves
// in the Sala transition editor, keeping only controls that work today (type and duration).
import { expect, it } from 'vitest'
import { scenes } from './scenes'
import type { RoomState } from './state'
import { show } from './testing'
import { waveformFromSpectrum, waveformPath } from './waveform'

const { editing, editingApart } = scenes
const { editor } = editing.state

const withEditor = (change: Partial<NonNullable<RoomState['editor']>>): RoomState =>
  ({ ...editing.state, editor: { ...editor, ...change } })

const editorSection = (html: string) =>
  html.split('class="panel editor')[1]?.split('</section>')[0] ?? ''

it('draws stacked lanes for both songs with names, passage window, bar ruler and curve colors', () => {
  const page = show(withEditor({
    transition: { type: 'bassSwap', beats: 16, seconds: 8 },
    suggestion: undefined,
  }))
  const section = editorSection(page.html)

  // Two stacked lanes with A · <from> and B · <to>
  expect(section).toContain('A · Maré')
  expect(section).toContain('B · Brisa')
  expect(section).toContain('class="chart"')
  expect(section.match(/class="lane"/g) ?? []).toHaveLength(2)

  // Passage highlight window and bar ruler (16 beats = 4 bars in 4/4)
  expect(section).toContain('class="window"')
  expect(section).toContain('class="ruler"')
  const ruler = section.split('class="ruler"')[1]?.split('</div>')[0] ?? ''
  for (const bar of [1, 2, 3, 4]) expect(ruler).toContain(`>${bar}<`)

  // Curves use the approved token colors and distinct dash patterns
  expect(section).toContain('var(--track-mint)')
  expect(section).toContain('var(--track-peach)')
  expect(section).toContain('stroke-dasharray="8 4"')
})

it('shows only controls that work today and promises no future parts', () => {
  const page = show(withEditor({ suggestion: undefined }))
  const section = editorSection(page.html)

  // Type and duration are present
  expect(section).toMatch(/Tipo/i)
  expect(section).toMatch(/Duração/i)

  // No disabled/placeholder controls promising filter, echo, loop, align, preset or preview playback
  for (const forbidden of ['Predefinição', 'Filtro', 'Efeitos', 'Eco curto', 'Loop', 'Alinhar batidas', 'Ouvir'])
    expect(section, `editor must not show "${forbidden}" in delivery 1`).not.toContain(forbidden)
})

it('uses Fechar and Salvar inside the editor, keeping Salvar disabled until something changes', () => {
  const unchanged = show(withEditor({ suggestion: undefined }))
  const section = editorSection(unchanged.html)

  // Scoped to the editor because the Header also has a "Salvar" button for the project.
  expect(section).toMatch(/<button[^>]*>Fechar<\/button>/)
  expect(section).toMatch(/<button[^>]*(?:disabled|aria-disabled="true")[^>]*>Salvar<\/button>/)
  expect(unchanged.click('Fechar')).toEqual([{ type: 'cancelTransition' }])
})

it('shows no fake bar numbers for a transition without a beat grid', () => {
  // Short 3 s crossfade when songs cannot be aligned: beats is fractional (e.g. 6.25) with no bar grid.
  const shortTransition = { type: 'crossfade' as const, beats: 6.25, seconds: 3 }
  const page = show(withEditor({
    transition: shortTransition,
    suggestion: undefined,
    choices: {
      ...editor.choices,
      crossfade: {
        durations: [{ beats: 6.25, seconds: 3 }],
        usual: 6.25,
        reason: 'Sem alinhar as batidas, uma troca mais longa soaria fora do ritmo.',
      },
    },
  }))
  const section = editorSection(page.html)

  const ruler = section.split('class="ruler"')[1]?.split('</div>')[0] ?? ''
  expect(ruler).not.toMatch(/>\d+</)
  expect(section).not.toMatch(/compassos?/i)
  expect(section).toContain('Sem alinhar as batidas, uma troca mais longa soaria fora do ritmo.')
})

it('keeps blocked types visible with their reason', () => {
  const page = show(editingApart.state)
  const section = editorSection(page.html)
  expect(section).toContain('As velocidades são distantes, e as batidas brigariam.')
})

it('derives real waveform peaks from spectrum responses and draws nothing when unavailable', () => {
  // Two bands, 4 steps: quiet, loud, quiet, medium.
  const levels = btoa(String.fromCharCode(0, 0, 200, 200, 10, 10, 100, 100))
  const peaks = waveformFromSpectrum({
    state: 'ready',
    firstStep: 0,
    stepsPerSecond: 4,
    edgesHz: [40, 400, 4000],
    unitDb: 0.3,
    levels,
  }, 48000, 0, 48000, 4)

  expect(peaks).toBeDefined()
  expect(peaks!.length).toBe(4)
  expect(peaks![1]).toBeCloseTo(1, 3)
  expect(peaks![0]).toBeLessThan(peaks![3])
  expect(peaks![3]).toBeLessThan(peaks![1])

  const path = waveformPath(peaks!, 0, 1000)
  expect(path).toContain('M')

  // No invented wave when spectrum is missing or pending.
  expect(waveformFromSpectrum({ state: 'none' }, 48000, 0, 48000, 4)).toBeUndefined()
  expect(waveformFromSpectrum({ state: 'pending' }, 48000, 0, 48000, 4)).toBeUndefined()
})
