import { createRoot } from 'react-dom/client'
import { StemModelQuestion } from '../components/StemModelQuestion'
import { Room } from '../room/Room'
import { scenes } from '../room/scenes'
import type { RoomAction } from '../room/state'
import { until } from './testClosing'

function check(ok: unknown, problem: string) {
  if (!ok) throw new Error(problem)
}

/** What only a real page shows about the notice before the download: the focus, Esc and what a reader hears. */
export async function testStemModelQuestion() {
  const answers: boolean[] = []
  const asked: RoomAction[] = []
  const answer = (accepted: boolean) => {
    answers.push(accepted)
    draw(false)
  }
  const host = document.body.appendChild(document.createElement('div'))
  const root = createRoot(host)
  const draw = (open: boolean) => root.render(<>
    <Room state={scenes.playing.state} act={action => { asked.push(action) }} />
    <StemModelQuestion open={open} downloadBytes={84141911} answer={answer} />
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
    const ways: [boolean, () => void][] = [
      [false, () => press(document.activeElement!, 'Escape')],
      [false, () => button('Recusar')!.click()],
      [true, () => button('Aceitar e baixar (84 MB)')!.click()],
    ]
    for (const [expected, leave] of ways) {
      answers.length = 0
      draw(true)
      // An Enter or a Space already on its way must not download anything.
      await until(() => dialog() && document.activeElement === button('Recusar'), 'The focus did not go to Recusar')
      const said = (attribute: string) => document.getElementById(dialog()!.getAttribute(attribute) ?? '')?.textContent ?? ''
      check(said('aria-labelledby') === 'Separar as músicas?', 'A reader does not hear the title')
      check(['só para uso pessoal e de pesquisa', 'Suas músicas ficam neste computador.']
        .every(part => said('aria-describedby').includes(part)), 'A reader does not hear the whole notice')
      // The Sala behind it does not hear the keys.
      press(dialog()!, ' ')
      check(!answers.length && !asked.length, 'Something outside the two buttons was obeyed')
      leave()
      await until(() => !dialog() && document.activeElement === opener, 'The focus did not come back after ' + expected)
      check(answers.length === 1 && answers[0] === expected, `Expected ${expected}, but the answer was ${answers.join()}`)
    }
  } finally {
    root.unmount()
    host.remove()
  }
}
