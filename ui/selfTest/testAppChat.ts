import { nativeTransport } from '../commandTransport'
import type { ChatLayout } from '../contract.generated'
import { until } from './testClosing'

const wait = 'The app shows no chat under the Sala'
const chat = () => document.querySelector<HTMLElement>('section[aria-label="Assistente IA"]')
const named = (name: string) => [...chat()!.querySelectorAll('button')].find(button => (button.ariaLabel ?? button.innerText).trim() === name)
const says = (text: string) => until(() => chat()?.innerText.includes(text), `The chat of the app does not say “${text}”`)

async function press(name: string) {
  await until(() => named(name), `The chat of the app has no button “${name}”`)
  named(name)!.click()
}

async function pressInWindow(name: string) {
  const found = () => [...document.querySelectorAll<HTMLElement>('[role="dialog"] button')].find(button => button.innerText.includes(name))
  await until(found, `The window of the app has no button “${name}”`)
  found()!.click()
}

async function ask(text: string) {
  const field = () => chat()?.querySelector('textarea')
  await until(field, 'The chat of the app has no field')
  field()!.focus()
  field()!.setRangeText(text, 0, field()!.value.length, 'end')
  field()!.dispatchEvent(new InputEvent('input', { bubbles: true, data: text, inputType: 'insertText' }))
  // The page draws what was written before Enter sends it.
  await new Promise(resolve => setTimeout(resolve, 50))
  field()!.dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', bubbles: true, cancelable: true }))
}

const layout: ChatLayout = { place: 'side', height: 250, width: 420 }
/** What a page that opens now would get. */
async function keepsLayout(when: string) {
  const { chat } = JSON.parse(await nativeTransport.send(JSON.stringify({ op: 'readChat' })))
  const { place, height, width } = chat?.layout ?? {}
  if (place !== layout.place || height !== layout.height || width !== layout.width)
    throw new Error(`The app did not keep the place and the size of the chat ${when}: ${JSON.stringify(chat?.layout)}`)
}

/**
 * Talks to the false agent of app/tests/SelfTest.cpp through the whole app: the screen, the engine and back. Throws what
 * went wrong. Call `inTheNextProject` after the project changed.
 */
export async function testAppChat() {
  await until(chat, wait)
  await nativeTransport.send(JSON.stringify({ op: 'chat', action: { kind: 'setLayout', layout } }))
  await keepsLayout('at once')
  await press('Assistente IA')
  await press('Conectar')
  // Both agents are ready and none was chosen, so the window asks which one, and then only the talk is left.
  await pressInWindow('Claude Code')
  await pressInWindow('Conversar com o Claude Code')
  await says('Claude Code')
  await ask('Oi')
  // It comes in two pieces, and then the request ends.
  await says('Resposta 1 do agente falso.')
  return {
    async inTheNextProject() {
      await until(chat, wait)
      await keepsLayout('in the next project')
      // What was said is of the person, not of the project.
      await says('Resposta 1 do agente falso.')
      await ask('Oi de novo')
      await says('Resposta 2 do agente falso.')
    },
  }
}
