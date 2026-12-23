// Runs the app the way a person receives it: only the files that ship, away from the build folder, in a path with
// accents. Usage: node analysis.test.mjs <deejAi executable> <beat model in the build folder>
import { after, before, test } from 'node:test'
import assert from 'node:assert/strict'
import { spawnSync } from 'node:child_process'
import { createHash } from 'node:crypto'
import { copyFileSync, existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { basename, dirname, join } from 'node:path'

const [builtApp, buildModel] = process.argv.slice(2)
const model = join('models', 'beat_this_final0.onnx')
// On Linux the library still comes from the build folder: packaging for Linux is not part of phase 1.
const shipped = [basename(builtApp), model, ...(process.platform === 'win32' ? ['onnxruntime.dll'] : [])]

const root = mkdtempSync(join(tmpdir(), 'deejAi instalação é ação '))
const installed = join(root, 'Programa')
const wav = join(root, 'canção.wav')

// 120 BPM in 4/4, as the 32-bit float WAV that the import writes.
function clickTrack(seconds, rate = 48000) {
  const samples = new Float32Array(seconds * rate)
  for (let beat = 0; 0.25 + beat / 2 < seconds - 0.1; ++beat)
    for (let i = 0; i < rate / 10; ++i) {
      const t = i / rate
      const accent = beat % 4 === 0 ? 0.6 : 0.3
      samples[Math.round((0.25 + beat / 2) * rate) + i] =
        accent * Math.exp(-40 * t) * (Math.sin(2 * Math.PI * 60 * t) + Math.sin(2 * Math.PI * 1500 * t)) / 2
    }
  const header = Buffer.alloc(44)
  header.write('RIFF', 0)
  header.writeUInt32LE(36 + samples.byteLength, 4)
  header.write('WAVEfmt ', 8)
  header.writeUInt32LE(16, 16)
  header.writeUInt16LE(3, 20) // float
  header.writeUInt16LE(1, 22) // mono
  header.writeUInt32LE(rate, 24)
  header.writeUInt32LE(rate * 4, 28)
  header.writeUInt16LE(4, 32)
  header.writeUInt16LE(32, 34)
  header.write('data', 36)
  header.writeUInt32LE(samples.byteLength, 40)
  return Buffer.concat([header, Buffer.from(samples.buffer)])
}

function analyze(cache) {
  const run = spawnSync(join(installed, basename(builtApp)), ['--self-test-analysis', wav, cache],
    { cwd: root, encoding: 'utf8', timeout: 60_000 })
  return { status: run.status, output: `${run.error ?? ''}${run.stdout}${run.stderr}` }
}

before(() => {
  for (const file of shipped)
    assert.ok(existsSync(join(dirname(builtApp), file)), `${file} is missing beside the app`)
  mkdirSync(join(installed, 'models'), { recursive: true })
  for (const file of shipped)
    copyFileSync(join(dirname(builtApp), file), join(installed, file))
  writeFileSync(wav, clickTrack(12))
})

// Windows holds the files of a program for a moment after it ends.
after(() => rmSync(root, { recursive: true, force: true, maxRetries: 20, retryDelay: 200 }))

test('the app analyses a song with the model and the ONNX Runtime from its own folder', () => {
  const cache = join(root, 'análise')
  const { status, output } = analyze(cache)
  assert.equal(status, 0, output)
  // Windows 11 has an older onnxruntime.dll in System32.
  assert.match(output, /ONNX Runtime 1\.32\.0/)
  const hash = createHash('sha256').update(readFileSync(wav)).digest('hex')
  assert.deepEqual(readdirSync(cache), [`${hash}.json`])
  const analysis = JSON.parse(readFileSync(join(cache, `${hash}.json`), 'utf8'))
  assert.ok(Math.abs(analysis.bpm - 120) < 1, `${analysis.bpm} BPM`)
  assert.ok(Math.abs(analysis.beats.length - 24) <= 1, `${analysis.beats.length} beats`)
})

test('the app never falls back to the model in the build folder', () => {
  assert.ok(existsSync(buildModel))
  const program = readFileSync(join(installed, basename(builtApp)))
  for (const path of [buildModel, buildModel.replaceAll('/', '\\')])
    for (const encoding of ['utf8', 'utf16le'])
      assert.ok(!program.includes(path, 0, encoding), `the program contains ${path}`)

  rmSync(join(installed, model))
  const cache = join(root, 'sem modelo')
  const { status, output } = analyze(cache)
  assert.equal(status, 1, output)
  assert.match(output, /ModelUnavailable/)
  assert.ok(!existsSync(cache))
})
