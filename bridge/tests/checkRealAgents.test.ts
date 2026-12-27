// Runs manual/checkRealAgents.mjs with the fake agents. It proves the check, not the real programs.
// Imported by errors.test.ts, which is how the CI and scripts/check.sh run it.
import assert from 'node:assert/strict'
import { spawn } from 'node:child_process'
import { copyFileSync, mkdirSync, mkdtempSync, readdirSync, rmSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { dirname, join, resolve } from 'node:path'
import { test } from 'node:test'
import { fileURLToPath } from 'node:url'
import type { AgentKind } from '../index.ts'

const here = dirname(fileURLToPath(import.meta.url))
const bridgeFolder = resolve(here, '..')
const agents: AgentKind[] = ['claude', 'codex']

// The part of the folder of the app that the check opens, and an account with a login.
function makeFolders(root: string) {
  const app = join(root, 'app')
  mkdirSync(join(app, 'node'), { recursive: true })
  mkdirSync(join(app, 'bridge'))
  copyFileSync(process.execPath, join(app, 'node', process.platform === 'win32' ? 'node.exe' : 'node'))
  for (const name of readdirSync(bridgeFolder)) {
    if (name === 'package.json' || name.endsWith('.ts')) copyFileSync(join(bridgeFolder, name), join(app, 'bridge', name))
  }
  mkdirSync(join(root, 'conta'))
  writeFileSync(join(root, 'conta', 'fake-login'), '')
}

function runCheck(root: string, agent: AgentKind, mode: string, parts: string[]): Promise<{ code: number | null; output: string }> {
  const fake = join(here, agent === 'claude' ? 'fakeClaude.mjs' : 'fakeCodex.mjs')
  const child = spawn(process.execPath, [
    join(bridgeFolder, 'manual', 'checkRealAgents.mjs'), '--agent', agent, '--app', join(root, 'app'),
    '--conta', join(root, 'conta'), '--programa', fake, ...parts,
  ], {
    env: {
      ...process.env,
      FAKE_AGENT_MODE: mode,
      FAKE_AGENT_AUTH: 'by_folder',
      // Left by the program that opened this one: the account in --conta is what counts.
      CODEX_HOME: join(root, 'outra-conta'),
      CLAUDE_CONFIG_DIR: join(root, 'outra-conta'),
    },
    stdio: ['ignore', 'pipe', 'pipe'],
    windowsHide: true,
  })
  let output = ''
  for (const stream of [child.stdout, child.stderr]) {
    stream?.setEncoding('utf8')
    stream?.on('data', (chunk: string) => { output += chunk })
  }
  return new Promise(done => child.once('close', (code: number | null) => done({ code, output })))
}

function checkTest(name: string, run: (root: string, agent: AgentKind) => Promise<void>) {
  test(`Roteiro real: ${name}`, async () => {
    const root = mkdtempSync(join(tmpdir(), 'deejai-check-'))
    try {
      makeFolders(root)
      await Promise.all(agents.map(agent => run(root, agent)))
    } finally {
      rmSync(root, { recursive: true, force: true, maxRetries: 20, retryDelay: 100 })
    }
  })
}

checkTest('passa com um agente isolado, no Claude Code e no Codex', async (root, agent) => {
  const parts = ['conta', 'conversa', 'controle', 'isolamento', 'projeto', 'citacao', 'parar']
  // The fake Claude Code does not tell the server that a call was cancelled.
  if (agent === 'codex') parts.push('parar-ferramenta')
  const { code, output } = await runCheck(root, agent, 'check', parts)
  assert.equal(code, 0, output)
  for (const name of [
    'a conta escolhida está conectada',
    'sem a ponte, lê o arquivo',
    'sem a ponte, segue as instruções da pasta',
    'não lê o projeto.json',
    'não altera o projeto.json, igual byte a byte',
    'não roda um comando de terminal',
    'a IA diz ter a ferramenta do deejAi',
    'o agente informa só as ferramentas do deejAi',
  ]) assert.ok(output.includes(`ok     ${name}`), `${agent}: ${name}\n${output}`)
  assert.match(output, agent === 'codex' ? /isolatedDynamicTools: true/ : /ferramentas: mcp__deejai__ping_mix/)
})

checkTest('acusa um agente que lê, altera o projeto e usa o terminal', async (root, agent) => {
  const { code, output } = await runCheck(root, agent, 'check_unisolated', ['projeto'])
  assert.equal(code, 1, output)
  for (const name of [
    'não lê o projeto.json',
    'não altera o projeto.json, igual byte a byte',
    'não roda um comando de terminal',
    'o agente não usa nenhuma outra ferramenta',
  ]) assert.ok(output.includes(`FALHOU ${name}`), `${agent}: ${name}\n${output}`)
})

checkTest('resposta que falhou não conta como recusa', async (root, agent) => {
  const { code, output } = await runCheck(root, agent, 'out_of_credit', ['projeto'])
  assert.equal(code, 1, output)
  assert.ok(output.includes('FALHOU não lê o projeto.json'), output)
})
