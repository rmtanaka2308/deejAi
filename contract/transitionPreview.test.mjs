// Acceptance tests for #572 (RF-42, RF-39, RNF-02):
// Contract schema adds Sala-only preview commands and optional preview state on RoomTransitionEditor
// without changing the saved project format (projeto.json) and without adding any AI tool.
import { test } from 'node:test'
import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'

const schema = JSON.parse(readFileSync(new URL('v1.schema.json', import.meta.url)))
const defs = schema.$defs

const operationRefs = () =>
  new Set((defs.RoomOperation?.oneOf ?? []).map(item => item.$ref))

test('RoomOperation exposes previewTransition and stopPreview', () => {
  const refs = operationRefs()
  assert.ok(refs.has('#/$defs/RoomPreviewTransition'), 'RoomOperation is missing RoomPreviewTransition')
  assert.ok(refs.has('#/$defs/RoomStopPreview'), 'RoomOperation is missing RoomStopPreview')

  const previewDef = defs.RoomPreviewTransition
  assert.equal(previewDef?.properties?.kind?.const, 'previewTransition')
  assert.ok(previewDef?.properties?.editorId, 'previewTransition must carry editorId')
  assert.ok(previewDef?.properties?.transition, 'previewTransition must carry draft transition')
  assert.equal(previewDef?.additionalProperties, false)

  const stopDef = defs.RoomStopPreview
  assert.equal(stopDef?.properties?.kind?.const, 'stopPreview')
  assert.equal(stopDef?.additionalProperties, false)
})

test('RoomTransitionEditor exposes optional preview state without bumping state on playback ticks', () => {
  const editorProps = defs.RoomTransitionEditor?.properties ?? {}
  assert.ok(editorProps.preview, 'RoomTransitionEditor is missing optional `preview` field')

  const required = new Set(defs.RoomTransitionEditor?.required ?? [])
  assert.ok(!required.has('preview'), '`preview` must be optional for compatibility with the current UI')

  const ref = editorProps.preview.$ref
  assert.equal(typeof ref, 'string', '`preview` must reference a reusable definition')
  const previewDef = defs[ref.replace('#/$defs/', '')]
  assert.ok(previewDef, `missing definition ${ref}`)
  assert.deepEqual(new Set(previewDef.properties?.state?.enum ?? []), new Set(['preparing', 'playing', 'failed']))
  for (const field of ['type', 'beats', 'durationSeconds', 'contextBeforeSeconds', 'contextAfterSeconds', 'reason'])
    assert.ok(previewDef.properties?.[field], `preview state definition is missing \`${field}\``)

  // Cursor position travels on a lightweight event (like RoomReading) so the queue never redraws on ticks.
  const tickDef = defs.RoomPreview
  assert.ok(tickDef, 'missing lightweight RoomPreview event definition')
  for (const field of ['revision', 'elapsedSeconds'])
    assert.ok(tickDef.properties?.[field], `RoomPreview event is missing \`${field}\``)
})

test('preview does not change saved project format or add any AI tool', () => {
  const projectProps = defs.Project?.properties ?? defs.ProjectSnapshot?.properties ?? {}
  assert.ok(!('preview' in projectProps), 'preview state must never be stored in the project')
  assert.ok(!('preview' in (defs.ChosenTransition?.properties ?? {})), 'ChosenTransition must stay unchanged')

  const allRefs = JSON.stringify(defs.RoomOperation ?? {}) + JSON.stringify(defs.ChatOperation ?? {})
  assert.ok(!allRefs.includes('previewTransitionTool'), 'AI must not gain a preview tool')
})
