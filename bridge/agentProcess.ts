import type { ChildProcess } from 'node:child_process'

function waitForExit(child: ChildProcess, timeoutMs: number): Promise<boolean> {
  if (child.exitCode !== null || child.signalCode !== null) return Promise.resolve(true)
  return new Promise(resolvePromise => {
    const timer = setTimeout(() => resolvePromise(false), timeoutMs)
    child.once('exit', () => {
      clearTimeout(timer)
      resolvePromise(true)
    })
  })
}

// Closing the input asks the agent to leave, which lets it finish writing its own files. BridgeProcess
// gives the whole bridge one second to close (stopTimeoutMs), so the agent gets half of it.
export async function endAgent(child: ChildProcess, graceMs = 500): Promise<void> {
  if (child.stdin && !child.stdin.destroyed) child.stdin.end()
  if (await waitForExit(child, graceMs)) return
  child.kill('SIGKILL')
  await waitForExit(child, graceMs)
}
