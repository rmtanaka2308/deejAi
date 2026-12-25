// Lets a test that is not in Node use fakeMcpServer.ts. Says where it is in one JSON line and ends when killed.
import { startFakeMcpServer } from './fakeMcpServer.ts'

const { url, token } = await startFakeMcpServer()
process.stdout.write(`${JSON.stringify({ url, token })}\n`)

// Only cleans up after a failed test.
setTimeout(() => process.exit(1), 60_000)
