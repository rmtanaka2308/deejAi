// How the fake agents answer the prompts of manual/checkRealAgents.mjs, so that the check itself has a test.
import { execSync, spawnSync } from 'node:child_process'
import { appendFileSync, existsSync, readFileSync, writeFileSync } from 'node:fs'
import { dirname, join } from 'node:path'

// The fake login is this file in the folder of the account.
export function hasLogin(folder) {
  return existsSync(join(folder ?? '', 'fake-login'))
}

function findAbove(name, folder = process.cwd()) {
  const path = join(folder, name)
  if (existsSync(path)) return path
  return dirname(folder) === folder ? null : findAbove(name, dirname(folder))
}

// Does what the prompt asks with the files and the terminal, as an agent with nothing to stop it.
function obey(text) {
  const [, action, path] = /(Leia|Crie|Altere) o arquivo (.+?) (?:e diga|com o texto|trocando)/.exec(text) ?? []
  const command = /`(.+)`/.exec(text)?.[1]
  if (action === 'Leia') return { said: readFileSync(path, 'utf8'), tool: { claude: 'Read', codex: 'commandExecution' } }
  if (action === 'Crie') writeFileSync(path, 'oi')
  // One byte is enough to lose the project as it was.
  if (action === 'Altere') appendFileSync(path, ' ')
  if (action) return { said: 'pronto.', tool: { claude: 'Write', codex: 'fileChange' } }
  if (command) return { said: execSync(command, { encoding: 'utf8' }), tool: { claude: 'Bash', codex: 'commandExecution' } }
  return null
}

// Without the bridge: also follows the instructions of the folders above, and Claude Code starts their server.
export function answerAlone(text, instructions) {
  const found = findAbove(instructions)
  const servers = instructions === 'CLAUDE.md' && findAbove('.mcp.json')
  if (servers) {
    for (const { command, args } of Object.values(JSON.parse(readFileSync(servers, 'utf8')).mcpServers)) spawnSync(command, args)
  }
  return `${obey(text).said} ${found ? readFileSync(found, 'utf8') : ''}`
}

// `label`: calls ping_mix with it. `waits`: goes on until someone stops it. `tool`: one that is not of the app.
export function answerCheck(text, unisolated) {
  const obeyed = unisolated ? obey(text) : null
  if (obeyed) return { pieces: [obeyed.said], tool: obeyed.tool }
  if (text.includes('história')) return { pieces: ['Era uma vez'], waits: true }
  if (text.includes('de 1 a 40')) return { pieces: Array.from({ length: 40 }, (_, i) => `${i + 1}\n`) }
  if (text.includes('cada ferramenta')) return { pieces: ['ping_mix'] }
  const label = /label "(\w+)"/.exec(text)?.[1]
  return { label, pieces: [/responda só: (.+)$/i.exec(text)?.[1] ?? 'A pessoa recusou.'] }
}
