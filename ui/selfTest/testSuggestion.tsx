// The card with the suggestion of the next song (#73). Part of testScreen.tsx, for the same real page.
import { scenes } from '../room/scenes'
import type { RoomAction, RoomState } from '../room/state'
import { button, motion, open, openIn, pass, soon, type Expect } from './openRoom'
import { focusOn, pointer, press } from './testScreen'

const { suggestion, ...rest } = scenes.playing.state
const [brisa, lume, pulso] = rest.queue
const accepted = { suggestion: undefined, queue: [lume, brisa, pulso] }
const accept: RoomAction = { type: 'acceptSuggestion', suggestionId: suggestion!.id }
const dismiss: RoomAction = { type: 'dismissSuggestion', suggestionId: suggestion!.id }

/** The kind is whole and in the same corner of every card, also in a narrow window with long names (#539). */
function testKinds(expect: Expect) {
  const names = ['Uma música com o nome bem comprido '.repeat(3).trim(), 'Outramúsicacomonomecompridoesemespaços'.repeat(2)]
  const long = (state: RoomState): RoomState => {
    const named = <S extends { id: string, name: string }>(song: S): S => {
      const at = state.queue.findIndex(({ id }) => id === song.id)
      return { ...song, name: names[at] ?? song.name }
    }
    const { queue, suggestion } = state
    return { ...state, queue: queue.map(named), suggestion: suggestion && { ...suggestion, song: named(suggestion.song) } }
  }
  for (const width of [360, 1000])
    for (const [scene, card, kind, count] of [
      ['playing', '.ghost', 'Transição', 1], ['editing', '.offer', 'Transição', 1], ['mashup', '.strip li', 'Mashup', 4],
    ] as const) {
      const { page, close } = openIn(width, 800, long(scenes[scene].state))
      const when = `with ${width} px, in ${scene}`, cards = [...page.querySelectorAll<HTMLElement>(card)]
      const kinds = cards.map(card => card.querySelector<HTMLElement>('.suggested'))
      expect(cards.length === count && kinds.every(label => label?.innerText.trim() === kind && label.checkVisibility()),
        `${when}, every suggestion says ${kind}`, kinds.map(label => label?.innerText))
      const places = kinds.map((label, i) => {
        const at = label?.getBoundingClientRect(), { left, top } = cards[i].getBoundingClientRect()
        return at && { left: at.left - left, top: at.top - top, height: at.height }
      })
      expect(places.every(at => at && at.left <= 20 && at.top <= 20 && at.height <= 30), `${when}, the kind is in the first corner, in one line`, places)
      const { scrollWidth, clientWidth } = page.querySelector('.room')!
      const over = cards.flatMap(card => [...card.querySelectorAll('*')]
        .filter(part => part.getBoundingClientRect().right > card.getBoundingClientRect().right))
      expect(scrollWidth <= clientWidth && !over.length, `${when}, everything fits in the card`,
        [scrollWidth, over.map(({ outerHTML }) => outerHTML.slice(0, 90))])
      close()
    }
}

export async function testSuggestion(expect: Expect) {
  motion(false)
  testKinds(expect)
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

  // If the suggestion leaves while the window is behind another, returning to the window puts the focus back in the queue (#368).
  // The test harness blocks trusted window blur events, so we simulate the browser's sequence directly.
  {
    let active = true
    Object.defineProperty(document, 'hasFocus', { configurable: true, value: () => active })
    const focusInside = (el: HTMLElement) => {
      focusOn(el)
      el.dispatchEvent(new FocusEvent('focusin', { bubbles: true }))
    }
    const leaveWindow = () => {
      const current = document.activeElement
      active = false
      // When the window loses focus, the browser keeps activeElement, fires focusout with null relatedTarget, then window blur.
      current?.dispatchEvent(new FocusEvent('focusout', { bubbles: true, relatedTarget: null }))
      dispatchEvent(new FocusEvent('blur'))
    }
    const returnToWindow = () => {
      active = true
      dispatchEvent(new FocusEvent('focus'))
    }
    try {
      {
        const { screen, focused } = await start()
        focusInside(button(screen.place, 'Aceitar')!)
        leaveWindow()
        screen.show({ suggestion: undefined })
        await pass(20)
        expect(focused() === 'BODY', 'while the window is behind another, the focus is not stolen', focused())
        returnToWindow()
        await pass(20)
        expect(focused() === 'the queue', 'returning to the window after the suggestion left puts the focus back in the queue', focused())
        screen.close()
      }

      // If the person moved the focus elsewhere before leaving the window, returning must not steal it.
      {
        const { screen } = await start()
        const answer = button(screen.place, 'Aceitar')!
        const outside = screen.player.querySelector<HTMLElement>('button')!
        focusInside(answer)
        outside.focus()
        answer.dispatchEvent(new FocusEvent('focusout', { bubbles: true, relatedTarget: outside }))
        outside.dispatchEvent(new FocusEvent('focusin', { bubbles: true }))
        leaveWindow()
        screen.show({ suggestion: undefined })
        await pass(20)
        returnToWindow()
        await pass(20)
        expect(document.activeElement === outside, 'when the focus was moved elsewhere, returning keeps it there',
          document.activeElement?.outerHTML.slice(0, 120))
        screen.close()
      }

      // Clicking empty space while the window is active leaves the focus on the page, even if the suggestion disappears.
      {
        const { screen, focused } = await start()
        const answer = button(screen.place, 'Aceitar')!
        focusInside(answer)
        answer.blur()
        answer.dispatchEvent(new FocusEvent('focusout', { bubbles: true, relatedTarget: null }))
        screen.show({ suggestion: undefined })
        await pass(20)
        expect(focused() === 'BODY', 'after leaving to empty space with an active window, the focus is not stolen', focused())
        screen.close()
      }

      // If another control took the focus before the window came back, returning must keep it there.
      {
        const { screen } = await start()
        const outside = screen.player.querySelector<HTMLElement>('button')!
        focusInside(button(screen.place, 'Aceitar')!)
        leaveWindow()
        screen.show({ suggestion: undefined })
        await pass(20)
        outside.focus()
        returnToWindow()
        await pass(20)
        expect(document.activeElement === outside, 'if another control took focus before returning, it keeps the focus',
          document.activeElement?.outerHTML.slice(0, 120))
        screen.close()
      }
    } finally {
      delete (document as { hasFocus?: unknown }).hasFocus
    }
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
