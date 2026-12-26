import { createRoot } from 'react-dom/client'
import { VersionQuestion } from '../components/VersionQuestion'
import { Room } from '../room/Room'
import { scenes } from '../room/scenes'
import type { RoomAction, RoomState } from '../room/state'
import { until } from './testClosing'

function check(ok: unknown, problem: string) {
  if (!ok) throw new Error(problem)
}

const project: RoomState['project'] = {
  name: 'Fim de tarde', unsaved: false,
  offer: { id: 'o1', kind: 'version', name: 'Praia', copiedAt: '2026-12-26T00:40:00Z', savedAt: '2026-12-24T22:05:00Z' },
}

/** What only a real page shows about the choice of a version: the focus, Esc and what a reader hears. */
export async function testVersionQuestion() {
  const asked: RoomAction[] = []
  const act = (action: RoomAction) => {
    asked.push(action)
    draw(false)
  }
  const host = document.body.appendChild(document.createElement('div'))
  const root = createRoot(host)
  const draw = (open: boolean) => root.render(<>
    <Room state={scenes.playing.state} act={act} />
    <VersionQuestion project={open ? project : { name: 'Fim de tarde', unsaved: false }} act={act} />
  </>)
  const dialog = () => document.querySelector<HTMLElement>('[role=alertdialog]')
  const button = (name: string) => [...dialog()?.querySelectorAll('button') ?? []].find(b => b.textContent === name)
  const press = (target: Element, key: string) =>
    target.dispatchEvent(new KeyboardEvent('keydown', { key, bubbles: true, cancelable: true }))

  try {
    draw(false)
    await until(() => host.querySelector('.room button'), 'The Sala did not open')
    const opener = host.querySelector<HTMLElement>('.room button')!
    opener.focus()
    const ways: [string, () => void][] = [
      ['cancel', () => press(document.activeElement!, 'Escape')],
      ['cancel', () => button('Cancelar')!.click()],
      ['saved', () => button('Abrir a versão salva')!.click()],
      ['copy', () => button('Abrir a cópia')!.click()],
    ]
    for (const [expected, leave] of ways) {
      asked.length = 0
      draw(true)
      // An Enter or a Space already on its way must not decide anything.
      await until(() => dialog() && document.activeElement === button('Cancelar'), 'The focus did not go to Cancelar')
      const said = (attribute: string) => document.getElementById(dialog()!.getAttribute(attribute) ?? '')?.textContent ?? ''
      check(said('aria-labelledby') === 'Qual versão você quer abrir?', 'A reader does not hear the title')
      check(['“Praia”', 'Cópia automática:', 'Versão salva:', 'Nenhuma das duas será apagada agora.']
        .every(part => said('aria-describedby').includes(part)), 'A reader does not hear the whole explanation')
      // The Sala behind it does not hear the keys.
      press(dialog()!, ' ')
      check(!asked.length, 'Something outside the three buttons was obeyed')
      leave()
      await until(() => !dialog() && document.activeElement === opener, 'The focus did not come back after ' + expected)
      check(JSON.stringify(asked) === JSON.stringify([{ type: 'answerProjectOffer', id: 'o1', answer: expected }]),
        `Expected ${expected}, but the page asked ${JSON.stringify(asked)}`)
    }
  } finally {
    root.unmount()
    host.remove()
  }
}
