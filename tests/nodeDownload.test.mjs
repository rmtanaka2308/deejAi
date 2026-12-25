// Proves how the build gets the Node that goes with the app, with a small file in place of the real one, so
// nothing comes from the internet.
// Usage: node nodeDownload.test.mjs <cmake> <cmake/Node.cmake>
import { afterEach, beforeEach, test } from 'node:test'
import assert from 'node:assert/strict'
import { spawnSync } from 'node:child_process'
import { createHash } from 'node:crypto'
import { existsSync, mkdirSync, mkdtempSync, readFileSync, readdirSync, rmSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { dirname, join } from 'node:path'
import { pathToFileURL } from 'node:url'

const [cmake, nodeModule] = process.argv.slice(2)
const windows = process.platform === 'win32'
const program = windows ? 'node.exe' : 'node'
let root

beforeEach(() => { root = mkdtempSync(join(tmpdir(), 'deejai-node-')) })
afterEach(() => rmSync(root, { recursive: true, force: true }))

function run(args, cwd = root) {
  const { status, stdout, stderr } = spawnSync(cmake, args, { cwd, encoding: 'utf8' })
  return { ok: status === 0, output: stdout + stderr }
}

// The same folders as the official file, with something the app does not need.
function makeArchive(content) {
  const name = windows ? 'node-v1.2.3-win-x64' : 'node-v1.2.3-linux-x64'
  const files = {
    [windows ? 'node.exe' : 'bin/node']: content,
    LICENSE: 'licence of Node',
    'node_modules/npm/LICENSE': 'licence of npm',
  }
  for (const [path, text] of Object.entries(files)) {
    mkdirSync(dirname(join(root, name, path)), { recursive: true })
    writeFileSync(join(root, name, path), text)
  }
  const archive = join(root, `${name}${windows ? '.zip' : '.tar.xz'}`)
  const made = run(['-E', 'tar', windows ? 'cf' : 'cJf', archive, ...(windows ? ['--format=zip'] : []), name])
  assert.ok(made.ok, made.output)
  return { archive, hash: createHash('sha256').update(readFileSync(archive)).digest('hex') }
}

function getNode({ archive, hash }) {
  const script = join(root, 'get.cmake')
  const quoted = [pathToFileURL(archive).href, hash, join(root, 'out').replaceAll('\\', '/')].map(text => `"${text}"`)
  writeFileSync(script, `include("${nodeModule}")\ndeejai_get_node(${quoted.join(' ')})\n`)
  return run(['-P', script])
}

const taken = () => readFileSync(join(root, 'out', program), 'utf8')

test('a file with another hash stops the build, says both hashes and leaves nothing to use', () => {
  const { archive, hash } = makeArchive('changed on the way')
  const expected = 'a'.repeat(64)
  const { ok, output } = getNode({ archive, hash: expected })
  assert.equal(ok, false)
  for (const text of ['Node', expected, hash]) assert.ok(output.includes(text), output)
  assert.equal(existsSync(join(root, 'out', program)), false)
})

test('the build takes only the program and its licence, and does not download them again', () => {
  const node = makeArchive('first')
  const first = getNode(node)
  assert.ok(first.ok, first.output)
  assert.equal(taken(), 'first')
  assert.equal(readFileSync(join(root, 'out', 'LICENSE'), 'utf8'), 'licence of Node')
  assert.equal(existsSync(join(root, 'out', 'node_modules')), false)
  // The CI keeps this folder between runs, so it must not hold the large file it came from.
  assert.ok(!readdirSync(join(root, 'out'), { recursive: true }).some(name => /\.(zip|xz)$/.test(name)))

  rmSync(node.archive)
  const again = getNode(node)
  assert.ok(again.ok, again.output)
  assert.equal(taken(), 'first')
})

test('another version takes the place of the one from before', () => {
  assert.ok(getNode(makeArchive('first')).ok)
  const { ok, output } = getNode(makeArchive('second'))
  assert.ok(ok, output)
  assert.equal(taken(), 'second')
})
