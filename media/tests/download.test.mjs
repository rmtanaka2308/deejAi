// How ../download.mjs treats who is on the other side, always in this computer. What the app does with the file, and with
// a server that answers something else, is in tests/StemModelTests.cpp.
import assert from 'node:assert/strict'
import { spawn } from 'node:child_process'
import { generateKeyPairSync, sign } from 'node:crypto'
import { once } from 'node:events'
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs'
import http from 'node:http'
import https from 'node:https'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { test } from 'node:test'

/** For 127.0.0.1 and signed by itself. Made here, so that no key is in the repository. */
function makeCertificate() {
  const { publicKey, privateKey } = generateKeyPairSync('ec', { namedCurve: 'P-256' })
  const der = (tag, ...parts) => {
    const body = Buffer.concat(parts.map(part => Buffer.from(part)))
    const size = body.length < 128 ? [body.length] : [0x82, body.length >> 8, body.length & 255]
    return Buffer.concat([Buffer.from([tag, ...size]), body])
  }
  const list = (...parts) => der(0x30, ...parts)
  const day = days => der(0x17, new Date(Date.now() + days * 864e5).toISOString().slice(2, 19).replace(/[-:T]/g, '') + 'Z')
  const ecdsaWithSha256 = list(der(0x06, [0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x02]))
  const name = list(der(0x31, list(der(0x06, [0x55, 0x04, 0x03]), der(0x0c, 'deejAi test'))))
  const address = list(der(0x06, [0x55, 0x1d, 0x11]), der(0x04, list(der(0x87, [127, 0, 0, 1]))))
  const content = list(der(0xa0, der(0x02, [2])), der(0x02, [1]), ecdsaWithSha256, name, list(day(-1), day(1)), name,
    publicKey.export({ type: 'spki', format: 'der' }), der(0xa3, list(address)))
  const whole = list(content, ecdsaWithSha256, der(0x03, [0], sign('sha256', content, privateKey)))
  return {
    cert: `-----BEGIN CERTIFICATE-----\n${whole.toString('base64')}\n-----END CERTIFICATE-----\n`,
    key: privateKey.export({ type: 'pkcs8', format: 'pem' }),
  }
}

async function listen(server) {
  server.listen(0, '127.0.0.1')
  await once(server, 'listening')
  return `127.0.0.1:${server.address().port}/weights.th`
}

async function download(url, { env = {}, silenceMs = [] } = {}) {
  const script = join(import.meta.dirname, '..', 'download.mjs')
  const child = spawn(process.execPath, [script, url, ...silenceMs], { env: { ...process.env, ...env } })
  let sent = '', said = ''
  child.stdout.on('data', data => { sent += data })
  child.stderr.on('data', data => { said += data })
  const [code] = await once(child, 'close')
  return { code, sent, said }
}

test('only HTTPS leaves this computer', async () => {
  const { code, sent, said } = await download('http://model.invalid/weights.th')
  assert.notEqual(code, 0)
  assert.equal(sent, '')
  // Not because that name does not exist.
  assert.match(said, /https:/)
})

test('a certificate that nobody vouches for is refused, even where the check was turned off', async t => {
  const folder = mkdtempSync(join(tmpdir(), 'deejai-download-'))
  t.after(() => rmSync(folder, { recursive: true, force: true }))
  const made = makeCertificate()
  let requests = 0
  const server = https.createServer(made, (_, answer) => { ++requests; answer.end('weights') })
  t.after(() => server.close())
  const url = 'https://' + await listen(server)

  const refused = await download(url, { env: { NODE_TLS_REJECT_UNAUTHORIZED: '0' } })
  assert.equal(refused.code, 20, refused.said)
  assert.equal(refused.sent, '')
  assert.equal(requests, 0)

  // The same server, for who trusts it.
  const trusted = join(folder, 'trusted.pem')
  writeFileSync(trusted, made.cert)
  const { code, sent, said } = await download(url, { env: { NODE_EXTRA_CA_CERTS: trusted } })
  assert.equal(code, 0, said)
  assert.equal(sent, 'weights')
})

test('a server that goes silent is not waited for forever', async t => {
  const server = http.createServer((_, answer) => { answer.writeHead(200, { 'content-length': 100 }).write('half') })
  t.after(() => { server.closeAllConnections(); server.close() })
  const { code, sent } = await download('http://' + await listen(server), { silenceMs: ['200'] })
  assert.equal(code, 20)
  assert.equal(sent, 'half')
})
