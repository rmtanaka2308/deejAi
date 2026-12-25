// The volume of the app in a real page (#284): where it is, how it opens and what the keys do on it. Part of testScreen.tsx.
import { createRoot } from 'react-dom/client'
import { flushSync } from 'react-dom'
import { nativeTransport } from '../commandTransport'
import { Room } from '../room/Room'
import { scenes } from '../room/scenes'
import type { RoomState } from '../room/state'
import { button, motion, open, pass, soon, withText, type Expect } from './openRoom'
import { focusOn, press } from './testScreen'

const volumeDb = 60 * Math.log10(0.8)
const state: RoomState = { ...scenes.first.state, output: { volumeDb, muted: false } }
const seen = (element?: Element | null) => !!element &&
  element.checkVisibility({ opacityProperty: true, visibilityProperty: true }) && element.getBoundingClientRect().width > 1
const box = (element?: Element | null) => element?.getBoundingClientRect() ?? new DOMRect(NaN, NaN)
const where = (element?: Element | null) => {
  const { left, right, top, bottom } = box(element)
  return [left, right, top, bottom].map(Math.round).join(', ')
}
const level = (element?: Element | null) => box(element).top + box(element).height / 2
const slider = (player: Element) => player.querySelector<HTMLInputElement>('input[type="range"]')
const mute = (player: Element) => button(player, 'Silenciar') ?? button(player, 'Tirar do mudo')

function arrive(at: HTMLElement) {
  press('Tab')
  focusOn(at)
  // A window behind the others, as in the CI, gives the focus without telling the page.
  if (!document.hasFocus()) at.dispatchEvent(new FocusEvent('focusin', { bubbles: true }))
}

export async function testVolume(expect: Expect) {
  motion(false)
  const screen = open(scenes.first.state)
  const { player } = screen
  const middle = () => ['Voltar ao começo', 'Pausar', 'Próxima'].map(name => where(button(player, name))).join(' | ')
  const before = middle()
  screen.show(state)
  const range = slider(player), icon = mute(player)
  if (!range || !icon) {
    expect(false, 'the player has a native slider and a button for the volume', player.innerText)
    screen.close()
    return motion()
  }
  const end = () => withText(player, '04:00')
  expect(!seen(range) && seen(icon), 'at rest, only the icon of the volume is on the screen', [seen(range), seen(icon)])
  expect(box(icon).left >= box(end()).right && Math.abs(level(icon) - level(end())) <= 3,
    'the icon is after the length of the song, in the same line', [where(end()), where(icon)])
  expect(middle() === before, `the volume leaves the buttons of the player where they were (${before})`, middle())

  arrive(range)
  await soon(() => seen(slider(player)))
  expect(seen(range) && !!withText(player, '80%'), 'with the focus, the slider opens and shows 80%', player.innerText)
  expect(middle() === before, `opening it leaves the buttons of the player where they were (${before})`, middle())
  screen.asked()
  press(' ')
  expect(!screen.asked().length, 'Space on the slider does not pause the Sala', 'an action')
  press('m')
  const [silence, ...others] = screen.asked()
  expect(silence?.type === 'setOutputVolume' && silence.muted && silence.volumeDb === volumeDb && !others.length,
    'M on the slider mutes and keeps the volume', silence ?? 'nothing')
  arrive(icon)
  await pass(20)
  expect(seen(range), 'from the slider to the icon, it stays open', 'closed')
  press(' ')
  expect(!screen.asked().some(({ type }) => type === 'pause' || type === 'play'), 'Space on the icon does not pause the Sala', 'an action')

  screen.show({ output: { volumeDb, muted: true } })
  const { left, width } = box(range)
  const marks = [...player.querySelectorAll('*')].filter(seen).map(box)
    .filter(({ width, height, top, bottom }) => width <= 4 && height >= 6 && top <= level(range) && bottom >= level(range))
    .map(mark => (mark.left + mark.width / 2 - left) / width)
  // The middle of the handle does not reach the ends of the slider.
  expect(marks.some(part => Math.abs(part - 0.8) < 0.07), 'while muted, a mark on the line stays at 80%', marks)
  focusOn(null)
  if (!document.hasFocus()) icon.dispatchEvent(new FocusEvent('focusout', { bubbles: true }))
  await soon(() => !seen(range))
  expect(!seen(range), 'when the focus leaves, only the icon stays', 'the slider')
  screen.close()
  await testNarrow(expect)
  motion()
}

/** A window of 400 px, inside this one. Its styles are the ones of the app. */
async function testNarrow(expect: Expect) {
  const frame = document.body.appendChild(document.createElement('iframe'))
  Object.assign(frame.style, { position: 'fixed', inset: '0', width: '400px', height: '700px', border: '0' })
  const page = frame.contentDocument!
  // The page of the app refuses a <style>, also in here (Content-Security-Policy in index.html).
  const styles = new (frame.contentWindow as Window & typeof globalThis).CSSStyleSheet()
  styles.replaceSync([...document.styleSheets].flatMap(sheet => [...sheet.cssRules]).map(rule => rule.cssText).join('\n'))
  page.adoptedStyleSheets = [styles]
  page.documentElement.style.cssText = document.documentElement.style.cssText
  page.body.style.margin = '0'
  const root = createRoot(page.body.appendChild(page.createElement('div')))
  flushSync(() => root.render(<Room state={state} act={() => {}} />))
  const player = page.querySelector('[aria-label="Reprodução"]')!, range = slider(player), pause = button(player, 'Pausar')
  const bar = player.querySelector('[role="slider"]'), before = where(pause)
  range?.focus()
  range?.dispatchEvent(new FocusEvent('focusin', { bubbles: true }))
  await soon(() => seen(slider(player)))
  const [open, round, line, panel] = [range, pause, bar, player].map(box)
  expect(seen(range) && open.top >= line.bottom && open.top >= round.bottom && open.left >= panel.left && open.right <= panel.right
    && open.bottom <= panel.bottom, 'in a narrow window, the open slider has a line of its own, inside the panel and below the bar',
  { slider: where(range), bar: where(bar), pause: where(pause), panel: where(player) })
  expect(where(pause) === before, `in a narrow window, Pausar stays where it was (${before})`, where(pause))
  root.unmount()
  frame.remove()
}

const ask = async (request: object) => JSON.parse(await nativeTransport.send(JSON.stringify(request)))
const wanted = { volumeDb: -12.5, muted: true }
const isWanted = (output?: typeof wanted) => output?.volumeDb === wanted.volumeDb && output.muted === wanted.muted

/** The real app keeps the volume outside the project. Gives what went wrong, and then the same after the project changed. */
export async function testAppVolume() {
  const before = await ask({ op: 'readProject' })
  const answer = await ask({ op: 'setOutputVolume', ...wanted })
  const after = await ask({ op: 'readProject' })
  const wrong: string[] = []
  if (!answer.ok || !isWanted(answer.room?.output)) wrong.push('volume of the app - not kept: ' + JSON.stringify(answer.error ?? answer.room?.output))
  if (after.revision !== before.revision || after.canUndo !== before.canUndo) wrong.push('volume of the app - it changed the project')
  return {
    wrong,
    async inTheNextProject() {
      const { room } = await ask({ op: 'readRoom' })
      return isWanted(room?.output) ? [] : ['volume of the app - lost with another project: ' + JSON.stringify(room?.output)]
    },
  }
}
