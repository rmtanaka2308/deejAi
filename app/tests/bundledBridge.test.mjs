// Copies what the app carries to talk to the AI and proves that it works there, on a computer without Node.
// A small program takes the place of the app, which does not open the bridge yet.
// Usage: node bundledBridge.test.mjs <app> <small program> <source of the bridge> <THIRD_PARTY.md>
import { after, test } from 'node:test'
import assert from 'node:assert/strict'
import { execFileSync } from 'node:child_process'
import { copyFileSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, symlinkSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { basename, dirname, join } from 'node:path'

const [app, probe, bridgeSource, thirdParty] = process.argv.slice(2)
const windows = process.platform === 'win32'
const nodeName = windows ? 'node.exe' : 'node'

// Not cpSync: on Windows, the one in Node 22 writes to a wrong folder when the path has accents
// (nodejs/node#58768).
function copyDir(from, to) {
  mkdirSync(to, { recursive: true })
  for (const entry of readdirSync(from, { withFileTypes: true })) {
    const copy = entry.isDirectory() ? copyDir : copyFileSync
    copy(join(from, entry.name), join(to, entry.name))
  }
}

// Spaces and accents, as in the folder of many people.
const outside = mkdtempSync(join(tmpdir(), 'deejAi em outra máquina '))
after(() => rmSync(outside, { recursive: true, force: true, maxRetries: 20, retryDelay: 100 }))
const folder = join(outside, 'app')
for (const part of ['node', 'bridge']) copyDir(join(dirname(app), part), join(folder, part))
const program = join(folder, basename(probe))
copyFileSync(probe, program)

// A folder of its own, never used by the program with its Node, because Windows may still hold the files of a
// program that just ran.
function appWithout(part) {
  const other = join(outside, `without-${part}`)
  for (const kept of part === 'node' ? ['bridge'] : ['node'])
    copyDir(join(dirname(app), kept), join(other, kept))
  const executable = join(other, basename(probe))
  copyFileSync(probe, executable)
  return executable
}
const missing = Object.fromEntries(['node', 'bridge'].map(part => [part, appWithout(part)]))

// Only what the system itself needs. On Linux the app starts the bridge with setsid.
function pathWithoutNode() {
  if (windows) return join(process.env.SystemRoot, 'System32')
  const tools = join(outside, 'tools')
  mkdirSync(tools, { recursive: true })
  symlinkSync(execFileSync('which', ['setsid'], { encoding: 'utf8' }).trim(), join(tools, 'setsid'))
  return tools
}

function open(executable = program, path = process.env.PATH) {
  // Windows also accepts Path, and two of them would leave the old one in use.
  const others = Object.entries(process.env).filter(([name]) => name.toUpperCase() !== 'PATH')
  const env = { ...Object.fromEntries(others), PATH: path }
  return JSON.parse(execFileSync(executable, { cwd: outside, env, encoding: 'utf8', timeout: 30_000 }))
}

test('a copy of the app opens the bridge on a computer without Node', () => {
  assert.deepEqual(open(program, pathWithoutNode()), { reply: { id: 'hello', ok: true, pong: true } })
})

// This computer has both elsewhere, in the PATH and in the source folder, and the app must not use them.
for (const [part, file] of [['node', nodeName], ['bridge', 'process.ts']]) {
  test(`without its own ${part}, the app says that ${file} is missing`, () => {
    const { error } = open(missing[part])
    assert.equal(error?.code, 'bridge_missing')
    assert.ok(error.message.includes(file), error.message)
    assert.ok(!error.message.includes(outside), 'the message shows a folder of the person')
    assert.notEqual(error.hint, '')
  })
}

test('the app carries the whole bridge and nothing made to test it', () => {
  const expected = readdirSync(bridgeSource)
    .filter(name => (name.endsWith('.ts') && !name.endsWith('.d.ts')) || name === 'package.json')
  assert.deepEqual(readdirSync(join(folder, 'bridge')).sort(), expected.sort())
  for (const name of expected)
    assert.ok(readFileSync(join(folder, 'bridge', name)).equals(readFileSync(join(bridgeSource, name))), name)
})

test('Node goes with its licence, and THIRD_PARTY.md has the version that goes', () => {
  const version = execFileSync(join(folder, 'node', nodeName), ['--version'], { encoding: 'utf8' }).trim().slice(1)
  const row = readFileSync(thirdParty, 'utf8').split('\n').find(line => line.startsWith('| Node.js'))
  assert.ok(row?.includes(`\`${version}\``), `THIRD_PARTY.md does not have Node.js ${version}`)

  const licence = readFileSync(join(folder, 'node', 'LICENSE'), 'utf8')
  // The licence of Node also holds the licences of what is inside it.
  for (const text of ['Node.js is licensed for use as follows', 'V8', 'OpenSSL', 'libuv', 'ICU'])
    assert.ok(licence.includes(text), `the licence does not mention ${text}`)
})
