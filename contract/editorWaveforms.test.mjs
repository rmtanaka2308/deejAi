// Acceptance tests for #571 (RF-42, RF-39, RF-07):
// Contract schema exposes optional waveform/window metadata on RoomTransitionEditor
// so the Sala can load real waveforms from the existing readSpectrum endpoint
// without changing the saved project format (projeto.json).
import { test } from 'node:test'
import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'

const schema = JSON.parse(readFileSync(new URL('v1.schema.json', import.meta.url)))
const defs = schema.$defs

test('RoomTransitionEditor exposes optional media and sample bounds for real waveforms', () => {
  const editorProps = defs.RoomTransitionEditor?.properties ?? {}
  assert.ok(editorProps.waveforms, 'RoomTransitionEditor is missing optional `waveforms` field')

  const ref = editorProps.waveforms.$ref
  assert.equal(typeof ref, 'string', '`waveforms` must reference a reusable definition')
  const waveDef = defs[ref.replace('#/$defs/', '')]
  assert.ok(waveDef, `missing definition ${ref}`)
  assert.ok(waveDef.properties.sampleRate, 'waveforms must carry sampleRate for readSpectrum')
  assert.ok(waveDef.properties.outgoing, 'waveforms must carry outgoing song info')
  assert.ok(waveDef.properties.incoming, 'waveforms must carry incoming song info')

  const songRef = waveDef.properties.outgoing.$ref
  assert.equal(typeof songRef, 'string', 'outgoing/incoming must reference a song waveform definition')
  const songDef = defs[songRef.replace('#/$defs/', '')]
  assert.ok(songDef, `missing definition ${songRef}`)
  for (const field of ['mediaId', 'minSample', 'maxSample', 'speed'])
    assert.ok(songDef.properties[field], `editor song waveform definition is missing \`${field}\``)
})

test('RoomTransitionDuration exposes optional passage window and optional bar count', () => {
  const durProps = defs.RoomTransitionDuration?.properties ?? {}
  assert.ok(durProps.window, 'RoomTransitionDuration is missing optional `window` field')

  const ref = durProps.window.$ref
  assert.equal(typeof ref, 'string', '`window` must reference a reusable definition')
  const winDef = defs[ref.replace('#/$defs/', '')]
  assert.ok(winDef, `missing definition ${ref}`)

  for (const field of [
    'outgoingStartSample', 'outgoingEndSample', 'outgoingSpeed',
    'incomingStartSample', 'incomingEndSample', 'incomingSpeed',
    'durationSeconds', 'bars',
  ])
    assert.ok(winDef.properties[field], `duration window definition is missing \`${field}\``)

  // Transitions without a beat grid (3 s short crossfade) must be able to omit `bars`.
  const required = new Set(winDef.required ?? [])
  assert.ok(!required.has('bars'), '`bars` must be optional so short crossfades without a beat grid show no false bars')
})

test('RoomTransitionEditor does not change saved project format', () => {
  const projectProps = defs.Project?.properties ?? defs.ProjectSnapshot?.properties ?? {}
  assert.ok(!('waveforms' in projectProps), 'waveform metadata must not be saved in the project')
  assert.ok(!('parts' in (defs.ChosenTransition?.properties ?? {})), 'delivery 1 must not add `parts` to saved ChosenTransition')
})
