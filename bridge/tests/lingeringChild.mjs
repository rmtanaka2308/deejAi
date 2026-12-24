import { spawn } from 'node:child_process'

// Outlives its parent unless somebody ends it, as the helpers of a real agent would. On Windows, Node
// ends its own children when it dies, which real agents do not do; "detached" turns that off there.
// Elsewhere it would move the child to another process group, which is not what is being tested.
// The time limit only cleans up after a failed test.
export function startLingeringChild() {
  return spawn(process.execPath, ['-e', 'setTimeout(() => {}, 60_000)'], {
    detached: process.platform === 'win32',
    stdio: 'ignore',
    windowsHide: true,
  })
}
