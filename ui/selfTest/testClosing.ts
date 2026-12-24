import { getNativeFunction } from '@juce-framework/webview'

export async function until(ok: () => unknown, problem: string) {
  for (let i = 0; !ok(); i++) {
    if (i === 100) throw new Error(problem)
    await new Promise(resolve => setTimeout(resolve, 20))
  }
}

/**
 * Presses the X of the window with something not saved, and throws what went wrong. The app asks over its own Sala, and
 * Esc goes back to it. An app that does not ask closes here, and the program ends without a result.
 */
export async function testClosing() {
  const question = () => document.querySelector('[role=alertdialog]')
  for (const time of ['first', 'second']) {
    window.__JUCE__.backend.emitEvent('pressClose', {})
    await until(() => question()?.contains(document.activeElement), `The ${time} X did not ask`)
    if (!await getNativeFunction('pressCloseAgain')())
      throw new Error('The app asked again outside the page, which was already asking')
    document.activeElement!.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true, cancelable: true }))
    await until(() => !question(), 'Esc did not take the question away')
  }
}
