// Choosing the two songs of a mashup in a real page (#484): what the lists do, where the focus goes, what the keys do and
// whether it fits in a narrow window. Part of testScreen.tsx.
import { chatScenes } from '../chat/scenes'
import { scenes } from '../room/scenes'
import type { RoomAction, RoomState } from '../room/state'
import { button, motion, open, openIn, pass, type Expect } from './openRoom'
import { openChat } from './testChat'
import { enter, focusOn, press } from './testScreen'

const { mashup, ...calm } = scenes.mashup.state
const working = scenes.separating.state.mashup

export async function testMashup(expect: Expect) {
  motion(false)
  const screen = open(calm)
  const find = (name: string) => screen.place.querySelector<HTMLElement>(`[aria-label="${name}"]`) ?? button(screen.place, name)
  function asks(wanted: RoomAction[], when: string) {
    const asked = JSON.stringify(screen.asked())
    expect(asked === JSON.stringify(wanted), `${when}, the screen asks for ${JSON.stringify(wanted)}`, asked)
  }
  function focusIs(name: string, when: string) {
    const { tagName, ariaLabel, textContent } = document.activeElement!
    expect(find(name) === document.activeElement, `${when}, the focus is on "${name}"`, `${tagName} ${ariaLabel ?? textContent}`)
  }
  async function use(name: string) {
    const control = find(name)
    expect(!!control, `there is a "${name}" to press`, 'none')
    if (!control) return
    focusOn(control)
    control.click()
    await pass(20)
  }
  async function choose(list: string, song: string) {
    const select = find(list) as HTMLSelectElement
    select.value = calm.queue.find(({ name }) => name === song)!.id
    select.dispatchEvent(new Event('change', { bubbles: true }))
    await pass(20)
  }
  const accepts = async (voiceId: string, baseId: string, when: string) => {
    await use('Aceitar mashup')
    asks([{ type: 'makeMashup', voiceId, baseId }], when)
  }

  await use('Mashup')
  asks([{ type: 'chooseMashup' }], 'pressing Mashup')
  screen.show({ mashup })
  if (!find('Escolher voz')) {
    expect(false, 'the person chooses the voice in a list called "Escolher voz"', 'no list')
    screen.close()
    return motion()
  }
  focusIs('Escolher voz', 'when the choice opens')
  await choose('Escolher voz', 'Brisa')
  await accepts('brisa', 'lume', 'after choosing Brisa for the voice')
  await use('Inverter voz e base')
  focusIs('Inverter voz e base', 'after changing the sides')
  await accepts('lume', 'brisa', 'after changing the sides')
  await use('Escolher Pulso sobre Cais')
  focusIs('Escolher voz', 'after choosing a suggestion')
  await accepts('pulso', 'cais', 'after choosing the suggestion of Pulso over Cais')
  // The app found a better pair meanwhile.
  screen.show({ mashup: { ...mashup, pairs: mashup.pairs.slice(1) } })
  await accepts('pulso', 'cais', 'with other suggestions')

  focusOn(find('Escolher base')!)
  press('Escape')
  asks([{ type: 'cancelMashup' }], 'pressing Esc in a list')
  screen.show({ mashup: undefined })
  focusIs('Mashup', 'back to the queue')

  screen.show({ mashup })
  await use('Aceitar mashup')
  screen.asked()
  screen.show({ mashup: working })
  // The person pressed a button that left. The same key again must not throw minutes of work away.
  press(' ')
  asks([{ type: 'pause' }], 'pressing Space when the work starts')
  expect(document.activeElement!.contains(find('Cancelar') ?? null) && document.activeElement !== document.body,
    'the focus goes to the work', document.activeElement!.tagName)
  enter(find('Cancelar')!)
  screen.show({ mashup: undefined })
  expect(document.activeElement !== document.body, 'the focus stays in the queue when the work ends', 'nowhere')
  screen.close()

  // Long names, with and without spaces. The suggestions are in one column and in two.
  const names = { voice: 'Uma música com o nome bem comprido', base: 'Outramúsicacomonomecompridoesemespaços' }
  const long = (state: RoomState): RoomState => ({ ...state, queue: state.queue.map((song, i) => ({ ...song, name: Object.values(names)[i] ?? song.name })) })
  const right = (part: Element) => part.getBoundingClientRect().right
  for (const width of [360, 500])
    for (const [state, what] of [
      [calm, 'the queue'], [scenes.mashup.state, 'the choice'], [{ ...calm, mashup: { ...working, ...names } }, 'the work'],
    ] as const) {
      const { page, close } = openIn(width, 700, long(state))
      const { scrollWidth, clientWidth } = page.querySelector('.room')!
      expect(scrollWidth <= clientWidth, `in a window of ${width} px, ${what} is not wider than the window`, scrollWidth)
      const over = [...page.querySelectorAll('[aria-label="Fila"] *')].filter(part => right(part) > right(part.parentElement!.closest('li, section')!) + 1)
      expect(!over.length, `in a window of ${width} px, nothing in ${what} leaves its own panel or card`, over.map(({ outerHTML }) => outerHTML.slice(0, 90)))
      close()
    }

  // As in the app, with the AI: the line of the automatic mode is over the choice, as it is over the queue.
  const app = openChat({ ...chatScenes.done.chat, autoMode: { on: true } }, scenes.mashup.state)
  const line = app.place.querySelector('.auto-mode')!, [toggle, words] = [...line.children].map(part => part.getBoundingClientRect().height)
  const tall = Math.round(line.getBoundingClientRect().height)
  expect(tall <= toggle + words + 16, 'over the choice, the line of the automatic mode is only as tall as what it says', tall + ' px')
  const { scrollHeight, clientHeight } = app.place
  expect(scrollHeight <= clientHeight, 'only the Sala scrolls, and not the whole window', `${scrollHeight} px in ${clientHeight}`)
  app.close()
  motion()
}
