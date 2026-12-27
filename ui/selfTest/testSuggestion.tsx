// The card with the suggestion of the next song (#73). Part of testScreen.tsx, for the same real page.
import { scenes } from '../room/scenes'
import type { RoomAction, RoomState } from '../room/state'
import { button, motion, open, pass, soon, type Expect } from './openRoom'
import { focusOn, pointer, press } from './testScreen'

const { suggestion, ...rest } = scenes.playing.state
const [brisa, lume, pulso] = rest.queue
const accepted = { suggestion: undefined, queue: [lume, brisa, pulso] }
const accept: RoomAction = { type: 'acceptSuggestion', suggestionId: suggestion!.id }
const dismiss: RoomAction = { type: 'dismissSuggestion', suggestionId: suggestion!.id }

export async function testSuggestion(expect: Expect) {
  motion(false)
  const start = async (state: RoomState = { ...rest, suggestion }) => {
    const screen = open(state)
    await pass(20)
    const asks = (wanted: RoomAction[], when: string) => {
      const asked = JSON.stringify(screen.asked())
      expect(asked === JSON.stringify(wanted), `${when}, the screen asks for ${JSON.stringify(wanted)}`, asked)
    }
    const spoken = () => screen.place.querySelector('[role="status"]')!.textContent!.trim()
    const focused = () => document.activeElement?.closest('.queue') ? 'the queue' : document.activeElement?.tagName ?? 'nothing'
    const row = (id: string) => screen.place.querySelector<HTMLElement>(`li[data-song="${id}"]`)!
    return { screen, asks, spoken, focused, row }
  }

  // The card leaves after the first click, and the list moves up under the pointer.
  for (const [name, action, after] of [['Aceitar', accept, accepted], ['Dispensar', dismiss, { suggestion: undefined }]] as const) {
    const { screen, asks } = await start()
    const { left, top, width, height } = button(screen.place, name)!.getBoundingClientRect()
    // Everywhere in the button, because what comes under each point is different.
    for (const part of [0.1, 0.5, 0.9]) {
      const at = { x: left + width * part, y: top + height / 2 }
      pointer('pointerdown', at)
      pointer('pointerup', at)
      asks([action], `a click on ${name}`)
      screen.show(after)
      await pass(100)
      pointer('pointerdown', at)
      pointer('pointerup', at)
      // As long as a double click takes. A song that would play waits less than this for a second press.
      await pass(550)
      asks([], `the second half of a double click on ${name}, ${part * 100}% into it`)
      screen.show({ ...rest, suggestion })
      await pass(20)
    }
    screen.close()
  }

  // By the keyboard, the focus must not be lost with the button.
  for (const [name, after] of [['Aceitar', accepted], ['Dispensar', { suggestion: undefined }]] as const) {
    const { screen, focused } = await start()
    const answer = button(screen.place, name)!
    focusOn(answer)
    // A window behind the others, as in the CI, does not tell the page.
    if (!document.hasFocus()) answer.dispatchEvent(new FocusEvent('focusin', { bubbles: true }))
    screen.show(after)
    await pass(20)
    expect(focused() === 'the queue', `after ${name}, the focus stays in the queue`, focused())
    screen.close()
  }

  // Tab and Esc answer it only while a song is being moved. Outside, Tab goes on to the next control.
  {
    const { screen, asks, spoken, row } = await start()
    focusOn(row('brisa'))
    expect(press('Tab'), 'Tab on a row that is not being moved goes on to the next control', 'taken by the screen')
    press('Escape')
    asks([], 'Tab and Esc on a row that is not being moved')
    press('Enter')
    await soon(() => spoken().startsWith('Movendo'))
    expect(spoken().includes('Tab aceita a sugestão'), 'taking a song says that Tab accepts the suggestion', spoken())
    expect(!press('Escape'), 'Esc dismisses the suggestion while a song is being moved', 'not taken by the screen')
    asks([dismiss], 'Esc while a song is being moved')
    screen.show({ suggestion: undefined })
    await pass(20)
    expect(document.activeElement === row('brisa'), 'after Esc, the song that is being moved keeps the focus', document.activeElement?.tagName)
    press('Escape')
    await pass(20)

    screen.show({ suggestion })
    press('Enter')
    await pass(20)
    expect(!press('Tab'), 'Tab accepts the suggestion while a song is being moved', 'not taken by the screen')
    asks([accept], 'Tab while a song is being moved')
    screen.show(accepted)
    await soon(() => spoken().includes('Lume'))
    expect(spoken().includes('Lume ficou em primeiro.'), 'accepting says which song comes next', spoken())
    screen.close()
  }
  motion()
}
