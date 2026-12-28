// A song that already played goes back to the queue, with its button and by dragging it (#285). Part of testScreen.tsx,
// for the same real page. The engine is false, so each answer of it is written here.
import { manySongs, scenes } from '../room/scenes'
import type { QueuedSong, RoomAction, RoomState } from '../room/state'
import { motion, open, pass, soon, type Expect } from './openRoom'
import { focusOn, pointer, press, type Point } from './testScreen'

const { state } = scenes.played
const [cais, vento, farol] = state.played!
/** The same song is in the queue too, so its name does not tell which row is the new one. */
const queue: QueuedSong[] = [state.queue[0], { ...cais, id: 'twin', ready: true }, ...state.queue.slice(1)]
const first: RoomState = { ...state, queue }

function start(from: RoomState, expect: Expect) {
  const screen = open(from)
  const inPlace = <T extends HTMLElement>(css: string) => [...screen.place.querySelectorAll<T>(css)]
  const spoken = () => screen.place.querySelector('[role="status"]')!.textContent!.trim()
  return {
    screen, spoken,
    past: () => inPlace('.past li'),
    rows: () => inPlace('[aria-label="Fila"] li').filter(row => !row.closest('.past')),
    title: () => inPlace('.past h3')[0],
    list: () => inPlace('.songs')[0],
    asks(wanted: RoomAction[], when: string) {
      const asked = JSON.stringify(screen.asked())
      expect(asked === JSON.stringify(wanted), `${when}, the screen asks for ${JSON.stringify(wanted)}`, asked)
    },
    async says(wanted: string, when: string) {
      await soon(() => spoken() === wanted, 500)
      expect(spoken() === wanted, `${when}, a screen reader says "${wanted}"`, spoken())
    },
    async focused(wanted: () => Element | undefined | null, what: string) {
      await soon(() => !!wanted() && document.activeElement === wanted(), 500)
      expect(!!wanted() && document.activeElement === wanted(), what, document.activeElement?.outerHTML.slice(0, 120))
    },
    /** What the engine sends when it took the song, in this place of the queue. */
    enters(songId: string, place: number, others: QueuedSong[] = []) {
      const { played, queue } = screen.state, song = played!.find(({ id }) => id === songId)!
      screen.show({
        played: played!.filter(({ id }) => id !== songId),
        queue: [...queue.slice(0, place - 1), { ...song, id: songId + '-again', replacesId: songId, ready: true }, ...queue.slice(place - 1), ...others],
      })
    },
  }
}

export async function testRequeue(expect: Expect) {
  const { screen, spoken, past, rows, list, asks, says, focused, enters } = start(first, expect)
  const button = (i: number) => past()[i]?.querySelector('button')
  if (past().length !== 3 || ![0, 1, 2].every(button)) {
    expect(false, 'each song that played has a button', past().map(row => row.innerText))
    return screen.close()
  }
  motion(false)
  const heard: string[] = []
  const status = screen.place.querySelector('[role="status"]')!
  const hearing = new MutationObserver(() => heard.push(spoken()))
  hearing.observe(status, { childList: true, characterData: true, subtree: true })

  focusOn(button(0)!)
  press(' ')
  asks([], 'pressing Space on the button')
  button(0)!.click()
  asks([{ type: 'requeueSong', songId: cais.id }], 'pressing the button')
  expect(past().length === 3, 'the card stays until the engine answers', past().length + ' cards')
  // Another song comes in with the answer, after it. Only the id tells them apart, because the name is the same.
  enters(cais.id, 5, [{ ...cais, id: 'other', ready: true }])
  await focused(() => rows()[4], 'the focus goes to the new row, and not to another one with the same name')
  await says('Coloquei Cais na fila de novo, na posição 5 de 6.', 'after the engine took the song')
  const after = screen.state
  screen.show({ playback: { ...after.playback!, position: 145 } })
  await pass(20)
  const told = () => heard.filter(text => text.startsWith('Coloquei')).length
  expect(told() === 1, 'it is said only once', heard)

  // Undo and redo bring the same states, but nobody pressed the button.
  screen.show(first)
  expect(past().length === 3, 'undo brings the card back', past().length + ' cards')
  focusOn(rows()[0])
  screen.show(after)
  await pass(20)
  expect(document.activeElement === rows()[0] && told() === 1, 'a redo moves no focus and does not say it again', heard)

  // The song started, or left, before the answer came.
  screen.show(first)
  focusOn(button(1)!)
  button(1)!.click()
  asks([{ type: 'requeueSong', songId: vento.id }], 'pressing the second button')
  screen.show({ played: [cais, farol] })
  await focused(() => screen.place.querySelector('[aria-label="Fila"] h2'),
    'without a new row, the focus goes to the title of the queue')
  await says('Coloquei Vento na fila de novo.', 'when the song already left the queue')

  screen.show(first)
  focusOn(button(2)!)
  button(2)!.click()
  asks([{ type: 'requeueSong', songId: farol.id }], 'pressing the third button')
  const why = 'Esta música já voltou para a fila.'
  screen.show({ notices: [{ id: 'refusal-1', tone: 'warning', text: why, actions: ['dismiss'] }] })
  await says(why, 'when the engine refuses')
  await focused(() => button(2), 'a refusal leaves the focus on the button')
  expect(past().length === 3, 'a refusal leaves the card where it was', past().length + ' cards')

  // The automatic order may put it far from what is on the screen.
  screen.show({ ...first, queue: manySongs(30).queue })
  focusOn(button(0)!)
  list().scrollTop = list().scrollHeight
  button(0)!.click()
  enters(cais.id, 2)
  await focused(() => rows()[1], 'the focus also goes to a new row that is out of sight')
  const inSight = () => {
    const row = rows()[1].getBoundingClientRect(), { top, bottom } = list().getBoundingClientRect()
    return row.top >= top - 1 && row.bottom <= bottom + 1
  }
  await soon(inSight, 500)
  expect(inSight(), 'the list scrolls to the new row', list().scrollTop)
  hearing.disconnect()
  motion()
  screen.close()
}

export async function testRequeueDrag(expect: Expect) {
  const { screen, past, rows, title, list, asks, says, focused, enters } = start(first, expect)
  motion(false)
  type By = Parameters<typeof pointer>[2]
  let hand: Point = { x: 0, y: 0 }
  const middle = (element: Element): Point => {
    const { left, width, top, height } = element.getBoundingClientRect()
    return { x: left + width / 2, y: top + height / 2 }
  }
  /** Below the middle of a row, the song would go after it. */
  const upper = (element: Element): Point => ({ ...middle(element), y: middle(element).y - element.clientHeight / 4 })
  function take(from: Element, by?: By) {
    // A short window may leave the card below the visible part of the list.
    from.scrollIntoView({ block: 'nearest' })
    hand = middle(from)
    pointer('pointerdown', hand, by)
  }
  function go(to: Point, by?: By) {
    for (let i = 1; i <= 4; ++i)
      pointer('pointermove', { x: hand.x + (to.x - hand.x) * i / 4, y: hand.y + (to.y - hand.y) * i / 4 }, by)
    hand = to
  }
  const drop = (by?: By) => pointer('pointerup', hand, by)
  const shows = (text: string) => screen.place.innerText.includes(text)
  async function sees(text: string, when: string) {
    await soon(() => shows(text), 500)
    expect(shows(text), `${when}, the screen says "${text}"`, 'nothing about it')
  }
  /** Everything as it was. */
  async function rest(when: string) {
    await pass(30)
    asks([], when)
    expect(past().length === 3 && rows().length === screen.state.queue.length && !shows('Fim da fila') && !shows('Posição '),
      `${when}, nothing changed and no space is open`, [past().length, rows().length])
  }

  // Between two songs of the queue.
  take(past()[0])
  go(middle(rows()[2]))
  const place = () => Number(/Posição (\d+)/.exec(list().innerText)?.[1])
  await soon(() => place() > 0, 500)
  const chosen = place()
  expect(chosen >= 2 && chosen <= 4, 'over the third row, the list opens a space near it and says "Posição N"', String(chosen))
  expect(past().length === 3 && past()[0].innerText.includes('Cais'), 'the card stays where it was, with no space there',
    past().map(row => row.innerText))
  const copy = [...screen.place.querySelectorAll<HTMLElement>('[aria-hidden="true"]')].find(element => element.innerText?.includes('Cais'))
  expect(!!copy && !copy.querySelector('button'), 'a copy without a button follows the mouse', copy ? 'one with a button' : 'none')
  drop()
  asks([{ type: 'requeueSong', songId: cais.id, afterId: queue[chosen - 2]?.id }], 'letting go in that space')
  enters(cais.id, chosen || 1)
  await focused(() => rows()[chosen - 1], 'the focus goes to the row that was let go')
  await says(`Coloquei Cais na fila de novo, na posição ${chosen} de 5.`, 'after letting go')

  // At the end, which is the line above the songs that played, also when nothing comes next.
  for (const [when, next] of [['with songs', queue], ['without songs', []]] as const) {
    screen.show({ ...first, queue: [...next] })
    take(past()[1])
    go(middle(title()))
    await sees('Fim da fila', `over the line, ${when} in the queue`)
    drop()
    asks([{ type: 'requeueSong', songId: vento.id }], `letting go on the line, ${when} in the queue`)
    enters(vento.id, next.length + 1)
    await says(`Coloquei Vento na fila de novo, na posição ${next.length + 1} de ${next.length + 1}.`, `at the end, ${when} in the queue`)
  }

  // Right after the one that plays, which is not in the list.
  screen.show(first)
  take(past()[0])
  go({ x: middle(rows()[0]).x, y: rows()[0].getBoundingClientRect().top + 2 })
  await sees('Posição 1', 'over the top of the first row')
  drop()
  asks([{ type: 'requeueSong', songId: cais.id, afterId: state.playback!.song.id }], 'letting go before the first song')
  enters(cais.id, 1)
  await focused(() => rows()[0], 'the focus goes to the first row')

  // Where it cannot go.
  screen.show({ ...first, queue: queue.map((song, i) => i ? song : { ...song, blocked: 'A troca para esta música já vai começar.' }) })
  const late = 'Aqui a música já está tocando ou vai começar. Solte mais abaixo.', outside = 'Solte na fila, acima da linha.'
  for (const [where, at, point, why] of [
    ['the player', () => screen.player, middle, late], ['a song about to start', () => rows()[0], upper, late],
    ['the songs that played', () => past()[1], middle, outside],
  ] as const) {
    const target = at()
    target.scrollIntoView({ block: 'nearest' })
    take(past()[0])
    go(point(target))
    await sees(why, 'over ' + where)
    const { cursor } = getComputedStyle(document.elementFromPoint(hand.x, hand.y)!)
    expect(cursor === 'not-allowed', `over ${where}, the mouse says no`, cursor)
    drop()
    await rest('letting go over ' + where)
  }

  // Giving up, and what never takes the song.
  screen.show(first)
  focusOn(rows()[3])
  take(past()[0])
  go(middle(title()))
  await sees('Fim da fila', 'before Esc')
  press('Escape')
  await rest('after Esc')
  await focused(() => rows()[3], 'Esc gives the focus back to what had it')
  drop()
  await rest('letting go after Esc')
  const own = past()[0].querySelector('button')
  expect(!!own, 'the card has a button', 'none')
  if (own) {
    take(own)
    go(middle(title()))
    await rest('dragging from the button')
    drop()
    await rest('letting go what was dragged from the button')
  }
  const touch = { by: 'touch' } as const
  take(past()[0], touch)
  go(middle(title()), touch)
  await rest('with a finger that moves at once, which is scrolling')
  drop(touch)
  take(past()[0], touch)
  await pass(350)
  go(middle(title()), touch)
  await sees('Fim da fila', 'with a finger that waited')
  drop(touch)
  asks([{ type: 'requeueSong', songId: cais.id }], 'letting go the finger')
  enters(cais.id, 5)

  // From the end of a long queue, the list scrolls back by itself.
  screen.show({ ...first, queue: manySongs(30).queue })
  list().scrollTop = list().scrollHeight
  const from = list().scrollTop
  take(past()[0])
  go({ x: hand.x, y: list().getBoundingClientRect().top + 12 })
  await soon(() => list().scrollTop < from - 100, 1000)
  expect(from > 100 && list().scrollTop < from - 100, 'the list scrolls up while the song waits near its top edge', [from, list().scrollTop])
  press('Escape')
  drop()
  motion()
  screen.close()
}
