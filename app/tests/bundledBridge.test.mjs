// Copies what the app carries to talk to the AI and proves that it works there, on a computer without Node.
// A small program takes the place of the app, which does not open the bridge yet.
// Usage: node bundledBridge.test.mjs <app> <small program> <source of the bridge> <THIRD_PARTY.md>
import { after, test } from 'node:test'
import assert from 'node:assert/strict'
import { execFileSync } from 'node:child_process'
import { copyFileSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, renameSync, rmSync, symlinkSync }
  from 'node:fs'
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

// On Windows the system takes a moment to release the handle of a program that just ran.
function renameWhenFree(from, to) {
  const pause = new Int32Array(new SharedArrayBuffer(4))
  for (let attempt = 1; ; attempt++) {
    try {
      renameSync(from, to)
      return
    } catch (error) {
      const waiting = error.code === 'EPERM' || error.code === 'EBUSY' || error.code === 'EACCES'
      if (!waiting || attempt === 20) throw error
      Atomics.wait(pause, 0, 0, 100)
    }
  }
}

// Spaces and accents, as in the folder of many people.
const outside = mkdtempSync(join(tmpdir(), 'deejAi em outra máquina '))
after(() => rmSync(outside, { recursive: true, force: true, maxRetries: 20, retryDelay: 100 }))
const folder = join(outside, 'app')
for (const part of ['node', 'bridge']) copyDir(join(dirname(app), part), join(folder, part))
const program = join(folder, basename(probe))
copyFileSync(probe, program)

// Only what the system itself needs. On Linux the app starts the bridge with setsid.
function pathWithoutNode() {
  if (windows) return join(process.env.SystemRoot, 'System32')
  const tools = join(outside, 'tools')
  mkdirSync(tools, { recursive: true })
  symlinkSync(execFileSync('which', ['setsid'], { encoding: 'utf8' }).trim(), join(tools, 'setsid'))
  return tools
}

function open(path = process.env.PATH) {
  // Windows also accepts Path, and two of them would leave the old one in use.
  const others = Object.entries(process.env).filter(([name]) => name.toUpperCase() !== 'PATH')
  const env = { ...Object.fromEntries(others), PATH: path }
  return JSON.parse(execFileSync(program, { cwd: outside, env, encoding: 'utf8', timeout: 30_000 }))
}

test('a copy of the app opens the bridge on a computer without Node', () => {
  assert.deepEqual(open(pathWithoutNode()), { reply: { id: 'hello', ok: true, pong: true } })
})

// This computer has both elsewhere, in the PATH and in the source folder, and the app must not use them.
for (const [part, file] of [['node', nodeName], ['bridge', 'process.ts']]) {
  test(`without its own ${part}, the app says that ${file} is missing`, () => {
    renameWhenFree(join(folder, part), join(folder, `${part}-away`))
    try {
      const { error } = open()
      assert.equal(error?.code, 'bridge_missing')
      assert.ok(error.message.includes(file), error.message)
      assert.ok(!error.message.includes(outside), 'the message shows a folder of the person')
      assert.notEqual(error.hint, '')
    } finally {
      renameWhenFree(join(folder, `${part}-away`), join(folder, part))
    }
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
