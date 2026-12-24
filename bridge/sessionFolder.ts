import { lstatSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join, resolve } from 'node:path'

// The name says which bridge made the folder and the marker proves it: the person may have a folder with
// a similar name, and other parts of the app also use the temporary folder.
const FOLDER_NAME = /^deejai-bridge-(\d+)-[A-Za-z0-9]{6}$/
const MARKER_FILE = 'deejai-bridge.json'
const markerText = (pid: number) => JSON.stringify({ createdBy: 'deejai-bridge', pid })

export type SessionFolder = {
  // An empty folder for the agent to run in.
  readonly cwd: string
  // Writes a file outside of cwd and returns its path.
  writeFile(name: string, text: string): string
  remove(): void
}

function isSameOrChildPath(candidate: string, parent: string): boolean {
  const normCandidate = resolve(candidate).toLowerCase()
  const normParent = resolve(parent).toLowerCase()
  if (normCandidate === normParent) return true
  const sep = process.platform === 'win32' ? '\\' : '/'
  const prefix = normParent.endsWith(sep) ? normParent : `${normParent}${sep}`
  return normCandidate.startsWith(prefix)
}

// The marker goes last. Something the agent started may still hold the folder, and what is left can only
// be recognized by it. The retries block the bridge, so they are few: the next bridge tries again.
function removeFolder(root: string) {
  const options = { recursive: true, force: true, maxRetries: 3, retryDelay: 20 }
  for (const name of readdirSync(root)) {
    if (name !== MARKER_FILE) rmSync(join(root, name), options)
  }
  rmSync(root, options)
}

export function createSessionFolder(projectDir?: string): SessionFolder {
  const root = mkdtempSync(join(tmpdir(), `deejai-bridge-${process.pid}-`))
  writeFileSync(join(root, MARKER_FILE), markerText(process.pid), 'utf8')
  const remove = () => {
    try {
      removeFolder(root)
    } catch {
      // Still in use, or already gone.
    }
  }
  if (projectDir && isSameOrChildPath(root, projectDir)) {
    remove()
    throw new Error('Isolated bridge working directory must not reside inside the project directory.')
  }
  const cwd = join(root, 'agent')
  mkdirSync(cwd)
  return {
    cwd,
    writeFile(name, text) {
      const path = join(root, name)
      writeFileSync(path, text, 'utf8')
      return path
    },
    remove,
  }
}

// Any answer other than "no such process" counts as running, and so does another program that got the
// same pid: then the folder just waits for a later cleanup.
function isRunning(pid: number): boolean {
  try {
    process.kill(pid, 0)
    return true
  } catch (error) {
    return (error as { code?: unknown }).code !== 'ESRCH'
  }
}

function isOurs(root: string, pid: number): boolean {
  // lstat describes a link itself, so a link to somewhere else is not a directory here.
  const stats = lstatSync(root)
  if (!stats.isDirectory()) return false
  // The temporary folder of Linux is shared with the other people who use the computer.
  if (process.getuid && stats.uid !== process.getuid()) return false
  return readFileSync(join(root, MARKER_FILE), 'utf8') === markerText(pid)
}

// Removes what bridges that crashed left behind. Never throws: this must not stop a bridge from opening.
export function removeLeftoverFolders() {
  const temporary = tmpdir()
  let names: string[] = []
  try {
    names = readdirSync(temporary)
  } catch {
    return
  }
  for (const name of names) {
    const pid = Number(FOLDER_NAME.exec(name)?.[1])
    if (!pid) continue
    const root = join(temporary, name)
    try {
      if (isOurs(root, pid) && !isRunning(pid)) removeFolder(root)
    } catch {
      // In doubt, it stays.
    }
  }
}
