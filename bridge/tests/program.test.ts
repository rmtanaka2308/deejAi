// Acceptance tests for finding newly installed agents without restarting the app (RF-10, RF-11, #456).
import assert from 'node:assert/strict'
import { chmodSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { delimiter, join } from 'node:path'
import { test } from 'node:test'
import { findAgentProgram } from '../program.ts'

function withTempDir(run: (dir: string) => void) {
  const dir = mkdtempSync(join(tmpdir(), 'deejai-find-agent-'))
  try {
    run(dir)
  } finally {
    rmSync(dir, { recursive: true, force: true })
  }
}

test('finds Codex in LOCALAPPDATA on Windows even when it is not in PATH yet', () => {
  withTempDir(dir => {
    const bin = join(dir, 'Programs', 'OpenAI', 'Codex', 'bin')
    mkdirSync(bin, { recursive: true })
    const exe = join(bin, 'codex.exe')
    // Minimal MZ header so isWindowsProgram accepts it.
    writeFileSync(exe, 'MZ\x90\x00')

    const found = findAgentProgram('codex', { PATH: '', LOCALAPPDATA: dir }, 'win32')
    assert.deepEqual(found, { command: exe })
  })
})

test('finds Claude Code and Codex in ~/.local/bin on Linux even when PATH misses it', () => {
  withTempDir(dir => {
    const bin = join(dir, '.local', 'bin')
    mkdirSync(bin, { recursive: true })
    for (const agent of ['claude', 'codex'] as const) {
      const program = join(bin, agent)
      writeFileSync(program, '#!/bin/sh\nexit 0\n')
      chmodSync(program, 0o755)
      const found = findAgentProgram(agent, { PATH: '', HOME: dir }, 'linux')
      assert.deepEqual(found, { command: program })
    }
  })
})

// The app may have been opened from any folder, as the one of a project that someone sent.
test('never takes a program from the current folder', () => {
  withTempDir(dir => {
    const before = process.cwd()
    for (const folder of ['.', join('.local', 'bin'), join('Programs', 'OpenAI', 'Codex', 'bin')]) {
      mkdirSync(join(dir, folder), { recursive: true })
      for (const name of ['claude', 'codex', 'claude.exe', 'codex.exe']) {
        writeFileSync(join(dir, folder, name), 'MZ\x90\x00')
        chmodSync(join(dir, folder, name), 0o755)
      }
    }
    process.chdir(dir)
    try {
      for (const agent of ['claude', 'codex'] as const)
        for (const platform of ['win32', 'linux'])
          for (const here of ['', '.', undefined]) {
            const env = { PATH: here, HOME: here, USERPROFILE: here, LOCALAPPDATA: here }
            const found = findAgentProgram(agent, env, platform)
            assert.equal('error' in found && found.error.code, 'agent_not_installed', `${agent}, ${platform}, ${here}`)
          }
    } finally {
      process.chdir(before)
    }
  })
})

// A path of Windows has the separator of the other systems in it.
test('on Linux, takes the first program of the PATH that can run', { skip: delimiter !== ':' }, () => {
  withTempDir(dir => {
    for (const [folder, mode] of [['text', 0o644], ['first', 0o755], ['.local/bin', 0o755]] as const) {
      mkdirSync(join(dir, folder), { recursive: true })
      writeFileSync(join(dir, folder, 'claude'), '#!/bin/sh\nexit 0\n')
      chmodSync(join(dir, folder, 'claude'), mode)
    }
    const env = { PATH: ['.', '', join(dir, 'text'), join(dir, 'first')].join(':'), HOME: dir }
    assert.deepEqual(findAgentProgram('claude', env, 'linux'), { command: join(dir, 'first', 'claude') })
  })
})
