// The button of shuffle in a real page (#210): where it is, how it looks on and off, and what the keys do on it. Part of
// testScreen.tsx.
import { scenes } from '../room/scenes'
import type { RoomState } from '../room/state'
import { button, motion, open, openNarrow, pass, soon, type Expect } from './openRoom'
import { focusOn, press } from './testScreen'

const name = 'Aleatório'
const off: RoomState = { ...scenes.first.state, automaticOrder: true }
const on: RoomState = { ...scenes.first.state, shuffle: true }
const box = (element?: Element | null) => element?.getBoundingClientRect() ?? new DOMRect(NaN, NaN)
const center = (element?: Element | null) => box(element).left + box(element).width / 2
const level = (element?: Element | null) => box(element).top + box(element).height / 2
const where = (element?: Element | null) => [box(element).left, box(element).top].map(Math.round).join(', ')
const clear = 'rgba(0, 0, 0, 0)'

/** Before Voltar ao começo and in its line, with the big button still in the middle. */
function inPlace(expect: Expect, player: Element, when: string) {
  const [shuffle, back, main, next] = [name, 'Voltar ao começo', 'Pausar', 'Próxima'].map(called => button(player, called))
  expect(Math.abs(center(main) - center(player)) <= 2, `${when}, Pausar is in the middle of the player`, [center(main), center(player)])
  expect(box(shuffle).left >= box(player).left && box(shuffle).right <= box(back).left && box(next).right <= box(player).right &&
    [back, main, next].every(other => Math.abs(level(shuffle) - level(other)) <= 3),
  `${when}, "${name}" is before Voltar ao começo, in the same line and inside the player`, [shuffle, back, main, next].map(where))
}

export async function testShuffle(expect: Expect) {
  motion(false)
  const screen = open(off)
  const { player } = screen, toggle = () => button(player, name)
  inPlace(expect, player, 'turned off')
  if (!toggle()) {
    screen.close()
    return motion()
  }
  const probe = player.appendChild(document.createElement('i'))
  probe.style.color = 'var(--action)'
  const action = getComputedStyle(probe).color
  probe.remove()
  function looks(pressed: boolean, when: string) {
    const at = toggle()!
    const dots = [...at.querySelectorAll('*')].filter(part => !part.closest('svg') && part.checkVisibility())
      .filter(part => box(part).width >= 4 && box(part).width <= 12 && box(part).width === box(part).height).length
    const look = [at.getAttribute('aria-pressed'), getComputedStyle(at).borderTopColor, dots].join(' | ')
    const wanted = [pressed, pressed ? action : clear, pressed ? 1 : 0].join(' | ')
    expect(look === wanted, `${when}, aria-pressed, the border and the dots are ${wanted}`, look)
  }
  looks(false, 'turned off')

  // By the keys. The mouse shows the tip of every button in testIcons.ts.
  press('Tab')
  focusOn(toggle()!)
  if (!document.hasFocus()) toggle()!.dispatchEvent(new FocusEvent('focusin', { bubbles: true }))
  const tip = () => screen.place.querySelector<HTMLElement>('[role="tooltip"]')!
  await soon(() => tip().checkVisibility())
  expect(tip().checkVisibility() && tip().textContent === name, `the focus shows the tip "${name}"`, tip().textContent)
  screen.asked()
  press(' ')
  expect(!screen.asked().length, 'Space on the button does not pause the Sala', 'an action')
  toggle()!.click()
  const asked = JSON.stringify(screen.asked())
  expect(asked === '[{"type":"setShuffle","on":true}]', 'pressing it asks for shuffle, once', asked)

  const before = where(toggle())
  const focused = toggle()
  screen.show({ automaticOrder: undefined, shuffle: true })
  expect(!document.getAnimations().length, 'with less motion, nothing moves when it turns on', document.getAnimations().length)
  looks(true, 'turned on')
  expect(document.activeElement === focused && toggle() === focused, 'the button keeps the focus', document.activeElement?.tagName)
  expect(where(toggle()) === before, `turning it on leaves it where it was (${before})`, where(toggle()))
  inPlace(expect, player, 'turned on')

  motion(true)
  // The focus has colors of its own.
  focusOn(null)
  await pass(20)
  screen.show({ automaticOrder: true, shuffle: undefined })
  const times = [...toggle()!.getAnimations({ subtree: true })].map(({ effect }) => Number(effect!.getComputedTiming().endTime))
  expect(times.length > 0 && times.every(ms => ms <= 200), 'it changes smoothly, in at most 200 ms', times)
  screen.close()

  motion(false)
  for (const state of [off, on]) {
    const { page, close } = openNarrow(state, 360)
    const when = `in a window of 360 px, turned ${state.shuffle ? 'on' : 'off'}`
    inPlace(expect, page.querySelector('[aria-label="Reprodução"]')!, when)
    const { scrollWidth } = page.documentElement
    expect(scrollWidth <= 360, `${when}, nothing is wider than the window`, scrollWidth)
    close()
  }
  motion()
}
