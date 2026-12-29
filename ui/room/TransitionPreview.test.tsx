// Acceptance tests for #572 (RF-42, RF-39, RNF-02):
// Draft transition preview in the Sala editor: Ouvir/Parar button, clock, playhead cursor over the
// waveforms, preparing & failure states, screen-reader summary without per-second announcements, and
// stopping cleanly on option changes, save, or close.
import { expect, it } from 'vitest'
import { scenes } from './scenes'
import type { RoomState } from './state'
import { show } from './testing'

const { editing } = scenes
const { editor } = editing.state

const withPreview = (preview: Record<string, unknown> | undefined): RoomState => ({
  ...editing.state,
  editor: {
    ...editor,
    suggestion: undefined,
    ...(preview ? { preview } : {}),
  } as RoomState['editor'],
})

const editorSection = (html: string) =>
  html.split('class="panel editor')[1]?.split('</section>')[0] ?? ''

it('shows an Ouvir button in the editor and starts preview without saving or altering the queue', () => {
  const page = show(withPreview(undefined))
  const section = editorSection(page.html)

  expect(section).toMatch(/<button[^>]*>[^<]*Ouvir[^<]*<\/button>/)
  expect(page.click(/Ouvir/)).toEqual([
    {
      type: 'previewTransition',
      songId: editor.songId,
      transition: { type: editor.transition.type, beats: editor.transition.beats },
    },
  ])
})

it('shows preparing state with a Parar button so the person can give up while files are prepared', () => {
  const page = show(withPreview({
    state: 'preparing',
    type: 'bassSwap',
    beats: 16,
    durationSeconds: 12,
    contextBeforeSeconds: 2,
    contextAfterSeconds: 2,
  }))
  const section = editorSection(page.html)

  expect(section).toContain('Preparando prévia')
  expect(section).toMatch(/<button[^>]*>[^<]*Parar[^<]*<\/button>/)
  expect(page.click(/Parar/)).toEqual([{ type: 'stopPreview' }])
})

it('shows Parar, clock and playhead cursor while playing, without per-second live-region spam', () => {
  const page = show(withPreview({
    state: 'playing',
    type: 'bassSwap',
    beats: 16,
    durationSeconds: 12,
    contextBeforeSeconds: 2,
    contextAfterSeconds: 2,
  }))
  const section = editorSection(page.html)

  expect(section).toMatch(/<button[^>]*>[^<]*Parar[^<]*<\/button>/)
  expect(section).toContain('class="playhead"')
  expect(section).toMatch(/\d+\s*s\s*\/\s*12\s*s/)
  // Clock must not be a live region that reads every second aloud.
  expect(section).not.toMatch(/class="preview-clock"[^>]*aria-live="polite"/)
  expect(section).not.toMatch(/class="preview-clock"[^>]*role="status"/)
  expect(page.click(/Parar/)).toEqual([{ type: 'stopPreview' }])
})

it('shows why the preview could not play and keeps Ouvir available to retry', () => {
  const reason = 'Não foi possível preparar o áudio da prévia.'
  const page = show(withPreview({
    state: 'failed',
    type: 'bassSwap',
    beats: 16,
    durationSeconds: 12,
    contextBeforeSeconds: 2,
    contextAfterSeconds: 2,
    reason,
  }))
  const section = editorSection(page.html)

  expect(section).toContain(reason)
  expect(section).toMatch(/<button[^>]*>[^<]*Ouvir[^<]*<\/button>/)
})
