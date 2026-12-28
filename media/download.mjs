// node download.mjs <url>
//
// Sends what is in that address to whoever started it, which is media/StemModel.cpp, because JUCE has no HTTPS on Linux.
// Ends with 0 when all of it went through, with 20 when the internet failed and with 21 when the address answered
// something else. It does not know if this is the right file: whoever receives it checks that.
import http from 'node:http'
import https from 'node:https'
import os from 'node:os'
import { pipeline } from 'node:stream/promises'

const [address, silenceMs = '30000'] = process.argv.slice(2)
const url = new URL(address)
// The tests have a server in this computer. For any other address https.get() refuses what is not HTTPS.
const { get } = url.protocol === 'http:' && url.hostname === '127.0.0.1' ? http : https

// The sound comes first.
os.setPriority(os.constants.priority.PRIORITY_BELOW_NORMAL)
try {
  const response = await new Promise((resolve, reject) => {
    // Nobody can turn the check of the certificate off, not even with NODE_TLS_REJECT_UNAUTHORIZED.
    const request = get(url, { rejectUnauthorized: true, timeout: Number(silenceMs) }, resolve)
    request.on('timeout', () => request.destroy(new Error('Nothing arrives')))
    request.on('error', reject)
  })
  // Going elsewhere is something else too. Only the address that was asked for counts.
  if (response.statusCode !== 200) process.exit(21)
  await pipeline(response, process.stdout)
} catch (error) {
  console.error(error.message)
  process.exit(20)
}
