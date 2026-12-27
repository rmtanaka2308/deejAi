import { createRoot } from 'react-dom/client'
import { RecoveryQuestion } from '../components/RecoveryQuestion'
import { Room } from '../room/Room'
import { scenes } from '../room/scenes'
import type { RoomAction, RoomState } from '../room/state'
import { until } from './testClosing'

function check(ok: unknown, problem: string) {
  if (!ok) throw new Error(problem)
}

const project: RoomState['project'] = {
  unsaved: false,
  offer: { id: 'r1', kind: 'recovery', songCount: 8, copiedAt: '2026-12-26T00:40:00Z' },
}

/** What only a real page shows about the recovery dialog: focus on Agora não, Esc, and what a reader hears. */
export async function testRecoveryQuestion() {
  const asked: RoomAction[] = []
  const act = (action: RoomAction) => {
    asked.push(action)
    draw(false)
  }
  const host = document.body.appendChild(document.createElement('div'))
  const root = createRoot(host)
  const draw = (open: boolean) => root.render(<>
    <Room state={scenes.empty.state} act={act} />
    <RecoveryQuestion project={open ? project : { unsaved: false }} act={act} />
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
      ['later', () => press(document.activeElement!, 'Escape')],
      ['later', () => button('Agora não')!.click()],
      ['delete', () => button('Apagar')!.click()],
      ['recover', () => button('Recuperar')!.click()],
    ]
    for (const [expected, leave] of ways) {
      asked.length = 0
      draw(true)
      // Focus starts on "Agora não" so an accidental Enter/Space never deletes or recovers.
      await until(() => dialog() && document.activeElement === button('Agora não'), 'The focus did not go to Agora não')
      const said = (attribute: string) => document.getElementById(dialog()!.getAttribute(attribute) ?? '')?.textContent ?? ''
      check(said('aria-labelledby') === 'Recuperar a última mixagem?', 'A reader does not hear the title')
      check([
        'O deejAi fechou antes de você salvar.',
        '8 músicas',
        'As últimas mudanças podem não estar nela.',
        'Se apagar, não dá para recuperar depois.',
      ].every(part => said('aria-describedby').includes(part)), 'A reader does not hear the whole explanation')
      // The Sala behind it does not hear the keys.
      press(dialog()!, ' ')
      check(!asked.length, 'Something outside the three buttons was obeyed')
      leave()
      await until(() => !dialog() && document.activeElement === opener, 'The focus did not come back after ' + expected)
      check(JSON.stringify(asked) === JSON.stringify([{ type: 'answerProjectOffer', id: 'r1', answer: expected }]),
        `Expected ${expected}, but the page asked ${JSON.stringify(asked)}`)
    }
  } finally {
    root.unmount()
    host.remove()
  }
}
