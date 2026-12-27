// Reads the app a person receives and proves that nothing made only to measure or to test went with it.
// Usage: node shipped.test.mjs <beat model in the build folder>
//          <app> <its page> <self-test program> <its page> <benchmark program> <its page>
// where each page is the folder with the files embedded in that program.
import { test } from 'node:test'
import assert from 'node:assert/strict'
import { execFileSync, spawnSync } from 'node:child_process'
import { readFileSync, readdirSync } from 'node:fs'
import { dirname, extname, join } from 'node:path'

const [buildModel, ...paths] = process.argv.slice(2)
const [app, selfTest, benchmark] = [0, 2, 4].map(first => {
  const page = Object.fromEntries(['index.html', 'app.js', 'app.css'].map(
    name => [name, readFileSync(join(paths[first + 1], name))]))
  return { folder: dirname(paths[first]), program: readFileSync(paths[first]), page }
})

// Text that only that code has, and that the compiler and the minifier keep as written.
const marks = [
  { owner: selfTest, program: ['--self-test', '--self-test-analysis', 'autoteste: '], page: ['interfaceReady'] },
  // Also matches the --timeline-benchmark option that the app used to have.
  { owner: benchmark, program: ['timeline-benchmark', 'deejAi Audio Load Worker'],
    page: ['getBenchmarkConfig', 'f0-3-timeline-webview'] },
]
const has = (bytes, text) => ['utf8', 'utf16le'].some(encoding => bytes.includes(text, 0, encoding))
const pageHas = ({ page }, text) => Object.values(page).some(file => has(file, text))

test('the page read here is the one inside each program', () => {
  for (const { program, page } of [app, selfTest, benchmark])
    for (const [name, file] of Object.entries(page))
      assert.ok(file.length > 0 && program.includes(file), `${name} is not in the program`)
})

test('the search finds every mark in the program that owns it', () => {
  for (const { owner, program, page } of marks) {
    for (const mark of [...program, ...page]) assert.ok(has(owner.program, mark), `"${mark}" is not in the program`)
    for (const mark of page) assert.ok(pageHas(owner, mark), `"${mark}" is not in the page`)
  }
})

test('the app carries neither the self-test nor the benchmark', () => {
  const found = marks.flatMap(({ program, page }) => [...program, ...page])
    .filter(mark => has(app.program, mark) || pageHas(app, mark))
  assert.deepEqual(found, [])
})

// app.analysis runs the self-test program, so this ties what it proves to the folder of the app.
test('the app has the model and the ONNX Runtime beside it, the same ones app.analysis uses', () => {
  const model = join('models', 'beat_this_final0.onnx')
  assert.ok(readFileSync(join(app.folder, model)).equals(readFileSync(buildModel)), 'another model')
  // On Linux the library still comes from the build folder: packaging for Linux is not part of phase 1.
  for (const file of [model, ...(process.platform === 'win32' ? ['onnxruntime.dll'] : [])])
    assert.ok(readFileSync(join(app.folder, file)).equals(readFileSync(join(selfTest.folder, file))), file)
})

test('the app never falls back to the model in the build folder', () => {
  for (const path of [buildModel, buildModel.replaceAll('/', '\\')])
    assert.ok(!has(app.program, path), `the program contains ${path}`)
})

test('the app has the separator that opens there, the script that downloads and the license of Demucs', () => {
  // Beside the app, where the test above checks onnxruntime.dll. Without one there, Windows would open the program with
  // an older one of its own and say nothing.
  const program = join(app.folder, process.platform === 'win32' ? 'deejai_separator.exe' : 'deejai_separator')
  // Without arguments it only says how to use it.
  const { status, stdout } = spawnSync(program, { encoding: 'utf8', env: { SystemRoot: process.env.SystemRoot } })
  assert.equal(status, 2)
  assert.equal(JSON.parse(stdout).code, 'usage')
  const source = join(import.meta.dirname, '..', '..')
  for (const [there, here] of [['separator/LICENSE-demucs.txt', 'separator/model/LICENSE-demucs.txt'],
    ['separator/download.mjs', 'media/download.mjs']])
    assert.ok(readFileSync(join(app.folder, there)).equals(readFileSync(join(source, here))), there)
})

// They are only for personal use and research (ADR 0015), so each person downloads them from who made them.
test('neither the app nor the repository has the weights of Demucs', () => {
  const inApp = readdirSync(app.folder, { recursive: true })
  const source = join(import.meta.dirname, '..', '..')
  const inRepository = execFileSync('git', ['ls-files'], { cwd: source, encoding: 'utf8' }).split('\n')
  assert.deepEqual([...inApp, ...inRepository].filter(name => ['.th', '.pt', '.pth'].includes(extname(name))), [])
})
