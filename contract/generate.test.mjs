import { test } from 'node:test'
import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import { stripTypeScriptTypes } from 'node:module'
import { generate } from './generate.mjs'

const schema = JSON.parse(readFileSync(new URL('v1.schema.json', import.meta.url)))
test('preserves tags, optional fields, tuples and parameter maps', () => {
  const types = generate(schema)
  for (const part of ['kind: "duplicate_clip"', 'targetTrackId?: string',
    'timeSignature: [Numerator, Denominator]', 'Record<string, number>', 'ok: false'])
    assert.ok(types.includes(part))
})

test('exposes automation commands, point pairs and both automated channels', () => {
  const types = generate(schema)
  for (const kind of ['add_automation_points', 'clear_automation'])
    assert.ok(types.includes(`kind: "${kind}"`), kind)
  for (const channel of ['Track', 'Master'])
    assert.match(types, new RegExp(`export type ${channel} = [{][^}]*automation[?]?:`))
  assert.match(types, /\[number, number\]/)
})

test('rejects unsupported nested keywords and ambiguous tags', () => {
  const changed = structuredClone(schema)
  changed.$defs.AddTrackCommand.properties.id.pattern = '.*'
  assert.throws(() => generate(changed), /keyword: pattern/)
  changed.$defs.AddTrackCommand.properties.id = { type: 'string' }
  changed.$defs.AddTrackCommand.properties.kind.const = 'remove_track'
  assert.throws(() => generate(changed), /unique constant tags/)
})

test('gives the interface the unit, limits, default and curve support of every effect parameter', async () => {
  assert.ok(schema.$defs.EffectTypes, 'the schema does not list the effect types')
  const types = generate(schema)
  assert.match(types, /export type EffectTypes = /)
  const module = 'data:text/javascript,' + encodeURIComponent(stripTypeScriptTypes(types))
  const { effectTypes } = await import(module)
  // ContractTests.cpp compares this part of the schema with the engine.
  const expected = Object.entries(schema.$defs.EffectTypes.properties).map(([name, effect]) =>
    [name, Object.fromEntries(Object.entries(effect.properties).map(
      ([param, { type, description, ...data }]) => [param, data]))])
  assert.deepEqual(effectTypes, Object.fromEntries(expected))
})

test('turns descriptions into doc comments, also beside a reference', () => {
  const types = generate({
    $ref: '#/$defs/Fade',
    $defs: {
      Shape: { description: 'How the volume moves.', type: 'string', enum: ['line', 'curve'] },
      Fade: {
        description: 'Fades a clip in.',
        type: 'object',
        properties: {
          kind: { description: 'Names the edit.', const: 'fade' },
          beats: { description: 'Length in beats.', type: 'number' },
          shape: { description: 'Shape of this fade.', $ref: '#/$defs/Shape' },
          clipIds: { description: 'Clips to fade.', type: 'array', items: { type: 'string' } }
        },
        required: ['kind', 'beats', 'clipIds'],
        additionalProperties: false
      }
    }
  }).replace(/\s+/g, ' ')
  for (const part of [
    '/** How the volume moves. */ export type Shape = "line" | "curve"',
    '/** Fades a clip in. */ export type Fade = {',
    '/** Names the edit. */ kind: "fade"',
    '/** Length in beats. */ beats: number',
    '/** Shape of this fade. */ shape?: Shape',
    '/** Clips to fade. */ clipIds: Array<string>'])
    assert.ok(types.includes(part), part)
})

// What the description must mention when the name of the field tells the unit.
const units = [
  [/^sample$|Samples?$/, /\bsamples?\b/],
  [/^sampleRate$/, /\bsamples per second\b|\bHz\b/],
  [/Beats?$/, /\bbeats?\b/],
  [/Db$/, /\bdB\b/],
  [/Hz$/, /\bHz\b/],
  [/Ms$/, /\bms\b|\bmilliseconds?\b/],
  [/^seconds$/, /\bseconds\b/],
  [/^bpm$/i, /\bBPM\b/],
  [/^pan$/i, /-1\b.*\b1\b/]
]
function undocumented({ $defs }) {
  const found = []
  const check = (name, path, node) => {
    // The value of a constant already says everything.
    if ('const' in node) return
    if (!node.description?.trim()) found.push(path + ' has no description')
    else for (const [field, unit] of units)
      if (field.test(name) && !unit.test(node.description)) found.push(path + ' does not tell its unit')
    visit(path, node)
  }
  const visit = (path, node) => {
    for (const [name, field] of Object.entries(node.properties ?? {})) check(name, path + '.' + name, field)
    for (const item of [node.items, node.additionalProperties, ...(node.prefixItems ?? [])])
      if (item) visit(path + '[]', item)
  }
  for (const [name, node] of Object.entries($defs)) check(name, name, node)
  return found
}

test('describes every command and every field, with its unit', () => {
  const found = undocumented(schema)
  assert.equal(found.length, 0, found.length + ' to describe:\n' + found.join('\n'))
})

test('notices a new field without a description or without its unit', () => {
  const changed = structuredClone(schema)
  const fields = changed.$defs.MoveClipCommand.properties
  fields.extraBeats = { type: 'number' }
  assert.ok(undocumented(changed).includes('MoveClipCommand.extraBeats has no description'))
  fields.extraBeats.description = 'Extra length.'
  assert.ok(undocumented(changed).includes('MoveClipCommand.extraBeats does not tell its unit'))
  fields.extraBeats.description = 'Extra length, in beats.'
  assert.ok(!undocumented(changed).some(problem => problem.startsWith('MoveClipCommand.extraBeats')))
})
