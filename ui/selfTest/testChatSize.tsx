// The size and the place of the chat (#455) in a real page. Part of testScreen.tsx, with the false engine of testChat.tsx.
import { flushSync } from 'react-dom'
import { chatScenes } from '../chat/scenes'
import type { ChatState } from '../chat/state'
import type { ChatLayout } from '../contract.generated'
import { manySongs, scenes } from '../room/scenes'
import { button, frames, soon, type Expect } from './openRoom'
import { openChat } from './testChat'
import { focusOn } from './testScreen'

const { long, started } = chatScenes
const beside = 'Pôr o chat ao lado', under = 'Pôr o chat embaixo'
const box = (element: Element) => element.getBoundingClientRect()

function open(layout?: ChatLayout, width = '', chat: ChatState = long.chat) {
  const screen = openChat({ ...chat, layout }, { ...scenes.playing.state, ...manySongs(30) }, width)
  const dock = screen.place.firstElementChild as HTMLElement
  const grip = () => screen.chat.querySelector<HTMLElement>('[role="separator"]')!
  return Object.assign(screen, {
    dock, grip,
    talk: () => screen.chat.querySelector<HTMLElement>('[aria-label="Conversa"]')!,
    room: () => screen.place.querySelector<HTMLElement>('.room')!,
    height: () => Math.round(box(screen.chat).height),
    width: () => Math.round(box(screen.chat).width),
    now: () => Number(grip().getAttribute('aria-valuenow')),
    most: () => Number(grip().getAttribute('aria-valuemax')),
    isBeside: () => box(screen.chat).left >= box(screen.place.querySelector('.room')!).right - 1,
    /** The layouts that the app was asked to keep since the last time. */
    kept: () => screen.asked().flatMap(action => action.kind === 'setLayout' ? [action.layout] : []),
    /** As a mouse does, also with the pointer far from the edge. */
    pointer(type: string, clientX: number, clientY: number) {
      const at = type === 'pointerdown' ? grip() : document.body
      flushSync(() => at.dispatchEvent(new PointerEvent(type, { bubbles: true, cancelable: true, clientX, clientY, pointerId: 1,
        pointerType: 'mouse', button: type === 'pointermove' ? -1 : 0, buttons: type === 'pointerup' ? 0 : 1 })))
    },
  })
}
type Screen = ReturnType<typeof open>
const json = JSON.stringify

/** The field and the buttons that play, which never leave the window. */
function inSight(screen: Screen, expect: Expect, when: string) {
  const { bottom, right } = box(screen.dock)
  for (const [name, element] of [['the field', screen.field], ['Pausar', button(screen.place, 'Pausar')!]] as const) {
    const at = box(element)
    expect(at.top >= 0 && at.bottom <= bottom + 1 && at.right <= right + 1 && at.height > 0, `${when}, ${name} is in sight`, at)
  }
  const pause = box(button(screen.place, 'Pausar')!), chat = box(screen.chat)
  expect(pause.bottom <= chat.top + 1 || pause.right <= chat.left + 1, `${when}, the chat does not cover Pausar`, [pause, chat])
}

async function testSize(expect: Expect) {
  const screen = open()
  expect(!screen.grip()?.checkVisibility(), 'the closed chat has no edge to drag', 'it has')
  await screen.open()
  const grip = screen.grip(), start = screen.height()
  expect(grip.getAttribute('aria-orientation') === 'horizontal' && !!grip.ariaLabel && grip.tabIndex === 0,
    'the edge is a separator with a name that the keys reach', grip.outerHTML)
  expect(start === Math.min(300, screen.most()) && screen.now() === start, 'it opens with the usual height', [start, screen.now()])
  inSight(screen, expect, 'with the usual height')

  screen.type('Quero mais')
  screen.field.setSelectionRange(2, 5)
  const talk = screen.talk()
  talk.scrollTop = 40
  await frames(2)
  const read = talk.scrollTop, y = box(grip).top + 4
  screen.pointer('pointerdown', 200, y)
  const mouse = new MouseEvent('mousedown', { bubbles: true, cancelable: true })
  grip.dispatchEvent(mouse)
  expect(mouse.defaultPrevented, 'pressing the edge does not take the focus or select text', 'it does')
  screen.pointer('pointermove', 200, y + 40)
  await frames(2)
  expect(screen.height() === start - 40 && screen.now() === start - 40, 'the edge follows the mouse', [screen.height(), screen.now()])
  expect(!screen.kept().length, 'nothing is kept before the mouse is let go', 'something')
  screen.pointer('pointerup', 200, y + 40)
  expect(json(screen.kept()) === json([{ place: 'bottom', height: start - 40 }]), 'letting go keeps the height once', 'another')
  await frames(2)
  expect(screen.field.value === 'Quero mais' && document.activeElement === screen.field && screen.field.selectionStart === 2,
    'the text, the focus and the cursor stay', [screen.field.value, document.activeElement?.outerHTML.slice(0, 80)])
  expect(Math.abs(talk.scrollTop - read) <= 1, 'the conversation stays where the person was reading', [read, talk.scrollTop])

  // Someone at the end of the conversation stays there.
  talk.scrollTop = talk.scrollHeight
  await frames(2)
  focusOn(screen.grip())
  screen.key('Home')
  await frames(3)
  expect(talk.scrollHeight - talk.scrollTop - talk.clientHeight < 8, 'a smaller chat still shows the end of the conversation', talk.scrollTop)
  expect(screen.height() === 190, 'Home goes to the smallest height', screen.height())
  inSight(screen, expect, 'with the smallest height')
  screen.key('ArrowUp')
  expect(screen.height() === 206, 'the up arrow gives 16 px', screen.height())
  screen.key('ArrowDown')
  screen.key('ArrowDown')
  expect(screen.height() === 190, 'the down arrow stops at the smallest height', screen.height())
  screen.key('End')
  expect(screen.height() === screen.most() && screen.most() === Math.max(190, innerHeight - 280), 'End goes to the biggest height',
    [screen.height(), screen.most()])
  inSight(screen, expect, 'with the biggest height')
  screen.key('Enter')
  expect(screen.height() === start, 'Enter goes back to the usual height', screen.height())
  expect(json(screen.kept().at(-1)) === json({ place: 'bottom' }), 'the usual height is kept as no choice', 'another')
  expect(!screen.played().length, 'none of these keys reaches the Sala', 'one does')

  // Esc in the middle of a drag gives up only the drag.
  screen.pointer('pointerdown', 200, y)
  screen.pointer('pointermove', 200, y + 60)
  screen.key('Escape')
  screen.pointer('pointerup', 200, y + 60)
  expect(screen.isOpen && screen.height() === start && !screen.kept().length, 'Esc undoes the drag and the chat stays open', screen.height())
  screen.key('End')
  flushSync(() => screen.grip().dispatchEvent(new MouseEvent('dblclick', { bubbles: true })))
  expect(screen.height() === start, 'two clicks on the edge go back to the usual height', screen.height())

  // The window gets smaller afterwards, and then big again.
  screen.key('End')
  const chosen = screen.height()
  screen.dock.style.height = '500px'
  await soon(() => screen.height() === 220)
  expect(screen.height() === 220 && screen.now() === 220, 'in a smaller window, the chat gives room to the Sala', screen.height())
  inSight(screen, expect, 'in a smaller window')
  screen.dock.style.height = ''
  await soon(() => screen.height() === chosen)
  expect(screen.height() === chosen, 'with room again, the chosen height is back', screen.height())
  screen.close()

  const again = open({ place: 'bottom', height: 200 })
  await again.open()
  expect(again.height() === 200, 'the chat opens with the height of the last time', again.height())
  again.close()
}

async function testPlace(expect: Expect) {
  const screen = open({ place: 'bottom', height: 200 }, '1200px')
  await screen.open()
  screen.type('Quero mais')
  screen.field.setSelectionRange(2, 5)
  const { field } = screen, talk = screen.talk()
  talk.scrollTop = talk.scrollHeight / 2
  await frames(2)
  /** The line at the top of what the person reads. */
  const line = () => [...talk.querySelectorAll('p, li')].find(one => box(one).bottom > box(talk).top + 1)?.textContent
  const read = line()
  const mouse = new MouseEvent('mousedown', { bubbles: true, cancelable: true })
  button(screen.chat, beside)!.dispatchEvent(mouse)
  expect(mouse.defaultPrevented, 'the mouse on the button of the place leaves the focus where it was', 'it does not')
  const same = async (when: string) => {
    await frames(3)
    expect(screen.field === field && screen.talk() === talk, `${when}, the chat is the same one`, 'another')
    expect(field.value === 'Quero mais' && field.selectionStart === 2 && document.activeElement === field,
      `${when}, the text, the cursor and the focus stay`, [field.value, field.selectionStart, document.activeElement?.outerHTML.slice(0, 80)])
    expect(line() === read, `${when}, the conversation stays where the person was reading`, [read, line()])
  }
  flushSync(() => button(screen.chat, beside)!.click())
  await same('beside the Sala')
  expect(screen.isBeside() && screen.width() === 400 && Math.abs(box(screen.chat).height - box(screen.dock).height) <= 1,
    'the chat is on the right, with 400 px and the whole height', [screen.width(), box(screen.chat).height])
  expect(json(screen.kept()) === json([{ place: 'side', height: 200 }]), 'the place is kept with the height of the other one', 'another')
  expect(screen.grip().getAttribute('aria-orientation') === 'vertical', 'the edge is now a vertical one', screen.grip().outerHTML)
  expect(/ao lado/.test(screen.said), 'a reader hears the new place', screen.said)
  inSight(screen, expect, 'beside the Sala')

  const x = box(screen.grip()).left + 4
  screen.pointer('pointerdown', x, 200)
  screen.pointer('pointermove', x - 50, 200)
  screen.pointer('pointerup', x - 50, 200)
  await same('after dragging the edge')
  expect(screen.width() === 450, 'dragging to the left makes it wider', screen.width())
  expect(json(screen.kept()) === json([{ place: 'side', height: 200, width: 450 }]), 'each place keeps its size', 'another')

  // An answer that is arriving goes on in the same place.
  const turns = screen.talk().childElementCount
  screen.show({ turns: [...long.chat.turns.slice(0, -1), { ...long.chat.turns.at(-1)!, answer: 'Chegou mais um pedaço' }] })
  expect(screen.talk().childElementCount === turns && /mais um pedaço/.test(talk.textContent!), 'an answer still arrives', 'it does not')

  // The Sala follows its own width: 1200 - 450 = 750 px is a narrow one, even in a wide window.
  const player = screen.place.querySelector('.player')!
  const isNarrow = () => box(player.querySelector('.controls')!).top >= box(player.querySelector('.now')!).bottom - 1
  expect(isNarrow(), 'a narrow Sala has the buttons under the names', box(player.querySelector('.controls')!))

  screen.place.style.width = '899px'
  await soon(() => !screen.isBeside())
  await same('in a narrow window')
  expect(!screen.isBeside() && screen.height() === 200, 'in a narrow window, the chat goes under the Sala with its height', screen.height())
  const move = button(screen.chat, beside)!
  expect(move.ariaDisabled === 'true' && !!move.getAttribute('aria-describedby'), 'the button says why it cannot go beside', move.outerHTML)
  flushSync(() => move.click())
  expect(!screen.kept().length, 'a narrow window does not change what was chosen', 'it does')
  screen.place.style.width = '900px'
  await soon(() => screen.isBeside())
  expect(screen.isBeside() && screen.width() === 340, 'with 900 px it is beside again, as wide as it fits', screen.width())
  inSight(screen, expect, 'with 900 px')
  const wide = [...screen.room().querySelectorAll('*')].filter(one => one.checkVisibility() && box(one).right > box(screen.room()).right + 1)
  expect(!wide.length, 'nothing of the Sala goes under the chat', wide.map(({ outerHTML }) => outerHTML.slice(0, 100)))
  screen.place.style.width = '1200px'
  await soon(() => screen.width() === 450)
  expect(screen.width() === 450, 'with room again, the chosen width is back', screen.width())

  screen.key('Escape')
  expect(!screen.isBeside() && screen.width() === 1200 && !isNarrow(), 'closed, it is the bar at the bottom and the Sala has the whole width', screen.width())
  await screen.open()
  expect(screen.isBeside() && screen.width() === 450, 'it opens again beside the Sala', screen.width())
  flushSync(() => button(screen.chat, under)!.click())
  expect(!screen.isBeside() && screen.height() === 200, 'going back under the Sala brings the height of there', screen.height())
  screen.close()

  // The whole warning of a request that cannot enter is in sight in both places.
  for (const place of ['bottom', 'side'] as const) {
    const urgent = open({ place, height: 190 }, '1200px', started.chat)
    await urgent.open()
    const last = [...urgent.talk().querySelectorAll('button')].at(-1)!
    expect(box(last).bottom <= box(urgent.talk()).bottom + 1, `${place}: the buttons of a conflict are in sight`, [box(last), box(urgent.talk())])
    urgent.close()
  }
}

export const testChatSize = { chatSize: testSize, chatPlace: testPlace }
