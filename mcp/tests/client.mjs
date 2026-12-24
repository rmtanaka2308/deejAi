// Talks to the server of ServerTests.cpp with the client of the bridge, and prints what it heard.
import { readFileSync } from 'node:fs'
import { assertLoopbackMcpTarget } from '../../bridge/isolation.ts'
import { createMcpClient } from '../../bridge/mcpClient.ts'

// In a file, like the bridge does for Claude Code, because anyone on the computer can read a command line.
const target = assertLoopbackMcpTarget(JSON.parse(readFileSync(process.argv[2], 'utf8')))
const client = createMcpClient(target)
const call = (name, args) =>
  client.callTool(name, args, new AbortController().signal).catch(error => ({ failed: error.message }))

console.log(JSON.stringify({
  tools: await client.listTools(),
  said: await call('say', { text: 'Olá, “Sala” 🎧\n' }),
  long: await call('say', { text: 'é'.repeat(200_000) }),
  refused: await call('say', { text: 'fail' }),
  broken: await call('say', { text: 'throw' }),
  wrong: await call('say', { texto: 'Olá' }),
  unknown: await call('shout', {}),
}))
