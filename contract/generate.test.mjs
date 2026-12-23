import { test } from 'node:test'
import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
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
