import { createRoot } from 'react-dom/client'
import { SaveQuestion, type SaveAnswer } from '../components/SaveQuestion'
import { Room } from '../room/Room'
import { scenes } from '../room/scenes'
import type { RoomAction } from '../room/state'

function check(ok: unknown, problem: string) {
  if (!ok) throw new Error(problem)
}
async function until(ok: () => unknown, problem: string) {
  for (let i = 0; !ok(); i++) {
    check(i < 100, problem)
    await new Promise(resolve => setTimeout(resolve, 20))
  }
}

const styleRules = (from: CSSStyleSheet | CSSGroupingRule): CSSStyleRule[] => [...from.cssRules].flatMap(rule =>
  rule instanceof CSSStyleRule ? rule : 'cssRules' in rule ? styleRules(rule as CSSGroupingRule) : [])
/**
 * The outline of an element that got the focus without the keyboard, when :focus-visible does not hold. The window has
 * no focus in the CI, and there :focus holds for nothing either, so for a moment its rules look for a mark instead.
 */
function focusedByMouse(element: HTMLElement) {
  const rules = [...document.styleSheets].flatMap(styleRules).map(rule => ({ rule, selector: rule.selectorText }))
    .filter(({ selector }) => selector.includes(':focus'))
  element.setAttribute('data-focused', '')
  for (const { rule, selector } of rules)
    rule.selectorText = selector.replaceAll(':focus-visible', ':not(*)').replace(/:focus(?!-)/g, '[data-focused]')
  const { outlineStyle, outlineWidth } = getComputedStyle(element)
  for (const { rule, selector } of rules) rule.selectorText = selector
  element.removeAttribute('data-focused')
  return { outlineStyle, outlineWidth }
}

/**
 * Asks over the Sala, in the same page and under the same rules as the app, and throws what went wrong.
 * The keys here are made up, so going around with Tab still has to be tried by hand in the scene page.
 */
export async function testSaveQuestion() {
  const answers: SaveAnswer[] = []
  const asked: RoomAction[] = []
  const act = (action: RoomAction) => { asked.push(action) }
  const answer = (given: SaveAnswer) => {
    answers.push(given)
    draw(false)
  }
  const host = document.body.appendChild(document.createElement('div'))
  const root = createRoot(host)
  const draw = (open: boolean) => root.render(<>
    <Room state={scenes.playing.state} act={act} />
    <SaveQuestion open={open} onAnswer={answer} />
  </>)
  const dialog = () => document.querySelector<HTMLElement>('[role=alertdialog]')
  const button = (name: string) => [...dialog()?.querySelectorAll('button') ?? []].find(b => b.textContent === name)
  const press = (target: Element, key: string, ctrlKey = false) =>
    target.dispatchEvent(new KeyboardEvent('keydown', { key, ctrlKey, bubbles: true, cancelable: true }))
  // The page forbids everything that is not its own, so an attempt to load or to style from elsewhere shows up here.
  const refused: string[] = []
  const onRefused = (event: SecurityPolicyViolationEvent) => { refused.push(event.violatedDirective) }
  document.addEventListener('securitypolicyviolation', onRefused)

  try {
    draw(false)
    await until(() => host.querySelector('.room button'), 'The Sala did not open')
    const opener = host.querySelector<HTMLElement>('.room button')!
    opener.focus()
    const ask = async () => {
      draw(true)
      // An Enter or a Space already on its way must not decide anything.
      await until(() => dialog() && document.activeElement === button('Cancelar'), 'The focus did not go to Cancelar')
    }

    await ask()
    const box = dialog()!
    const said = (attribute: string) => document.getElementById(box.getAttribute(attribute) ?? '')?.textContent
    check(said('aria-labelledby') === 'Salvar a mixagem?', 'A reader does not hear the title')
    check(said('aria-describedby') === 'Se não salvar, você perde o que mudou.', 'A reader does not hear the explanation')
    check(opener.closest('[aria-hidden=true], [inert]'), 'A reader still finds the Sala behind the question')

    // Who opened it with the mouse also sees where the focus is.
    const { outlineStyle, outlineWidth } = focusedByMouse(button('Cancelar')!)
    check(outlineStyle === 'solid' && parseFloat(outlineWidth) >= 2, 'The focus on Cancelar is not visible')

    // Nothing behind it answers to the mouse or to the keys.
    const corner = document.elementFromPoint(1, 1) as HTMLElement
    check(!host.contains(corner), 'The mouse still reaches the Sala')
    // Left alone, a click there takes the focus to the page, where the Sala hears the next Space.
    const pressed = new MouseEvent('mousedown', { bubbles: true, cancelable: true })
    check(!corner.dispatchEvent(pressed), 'A click outside takes the focus away')
    corner.click()
    press(box, ' ')
    press(box, 'z', true)
    check(dialog() === box && !answers.length && !asked.length, 'Something outside the three buttons was obeyed')

    // The look comes from the same place as that of the Sala.
    const header = host.querySelector('.room-header')!
    const colors = () => [box, header].map(element => getComputedStyle(element).backgroundColor)
    const [before] = colors()
    check(colors().every(color => color === before), 'The question does not have the color of the panels')
    document.documentElement.style.setProperty('--surface-panel', 'rgb(1, 2, 3)')
    check(colors().every(color => color === 'rgb(1, 2, 3)'), 'A token did not change both')
    const sheets = [...document.styleSheets].flatMap(sheet => [...sheet.cssRules]).map(rule => rule.cssText).join('\n')
    const classes = [...document.querySelectorAll('[data-slot]')].flatMap(element => [...element.classList])
    check(classes.length, 'The question has no style')
    // The name has to end there: .border-input is not a rule for border.
    for (const name of classes)
      check(sheets.split('.' + CSS.escape(name)).slice(1).some(rest => !/^[\w\\-]/.test(rest)), 'No rule for the class ' + name)

    const ways: [SaveAnswer, () => void][] = [
      ['cancel', () => press(document.activeElement!, 'Escape')],
      ['cancel', () => button('Cancelar')!.click()],
      ['discard', () => button('Não salvar')!.click()],
      ['save', () => button('Salvar')!.click()],
    ]
    for (const [expected, leave] of ways) {
      answers.length = 0
      await ask()
      leave()
      await until(() => !dialog() && document.activeElement === opener, 'The focus did not come back after ' + expected)
      check(answers.join() === expected, `Expected ${expected}, but the answer was ${answers.join()}`)
    }
    // The Sala hears the keys again, which also proves that the silence above was not by chance.
    press(document.body, ' ')
    check(asked.map(action => action.type).join() === 'pause', 'The Sala did not get its keys back')
    check(!refused.length, 'The page refused ' + refused.join())
  } finally {
    root.unmount()
    host.remove()
    document.documentElement.style.removeProperty('--surface-panel')
    document.removeEventListener('securitypolicyviolation', onRefused)
  }
}
