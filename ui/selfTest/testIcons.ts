// The buttons drawn as icons, in the header, in the player and in the queue (#243). Part of testScreen.tsx, for the same real page.
// `role="tooltip"` marks what shows the name of a button. The mouse here is made of events, so :hover never holds.
import { manySongs, scenes } from '../room/scenes'
import type { RoomState } from '../room/state'
import { open, pass, type Expect } from './openRoom'
import { focusOn, pointer, press } from './testScreen'

const project = { name: 'Fim de tarde', unsaved: false, opens: true }
/** What the app sends, with a project that can be opened too. */
const calm: RoomState = { ...scenes.first.state, project, blocked: {} }
const { blocked } = scenes.refused.state

export async function testIcons(expect: Expect) {
  const screen = open(calm)
  const part = (name: string) => screen.place.querySelector<HTMLElement>(name)!
  const header = part('.room-header'), queue = part('[aria-label="Fila"]')
  const words = (element: HTMLElement) => element.innerText.replace(/\s+/g, ' ').trim()
  const buttons = (inside: HTMLElement) => [...inside.querySelectorAll('button')].filter(button => button.checkVisibility())
  const nameOf = (button: HTMLElement) => button.ariaLabel ?? words(button)
  const button = (name: string) => buttons(screen.place).find(button => nameOf(button) === name)!
  const middle = (element: Element) => {
    const { left, width, top, height } = element.getBoundingClientRect()
    return { x: left + width / 2, y: top + height / 2 }
  }

  // Less text on the screen.
  function reads(element: HTMLElement, wanted: string, when: string) {
    expect(words(element) === wanted, `${when}, the screen reads "${wanted}"`, words(element))
  }
  const places = () => buttons(header).map(middle).map(({ x, y }) => `${Math.round(x)}, ${Math.round(y)}`).join('; ')
  reads(header, 'deejAi Sala Fim de tarde', 'with nothing to save')
  reads(queue, 'Fila · 3 01 Brisa · Lia Vale 03:52 02 Lume · Caio Luz 04:12 03 Pulso · Sol Prado 03:28', 'in the queue')
  const calmPlaces = places()
  screen.show({ project: { ...project, unsaved: true }, blocked })
  reads(header, 'deejAi Sala Fim de tarde', 'with something to save and nothing to undo')
  expect(places() === calmPlaces, `the buttons of the header stay where they were (${calmPlaces})`, places())
  screen.show({ project: { ...project, unsaved: true, saving: true } })
  reads(header, 'deejAi Sala Fim de tarde · Salvando…', 'while the project is saved')
  screen.show(calm)

  const all = ['Projeto', 'Abrir projeto', 'Salvar', 'Desfazer', 'Refazer', 'Adicionar músicas', 'Adicionar pasta',
    'Remover Brisa', 'Remover Lume', 'Remover Pulso']
  const drawn = [header, queue].flatMap(buttons).filter(button => {
    const { width, height } = button.getBoundingClientRect(), picture = button.querySelector('svg')?.getBoundingClientRect()
    return !words(button) && width >= 34 && height >= 34 && picture && picture.width >= 16 && picture.height >= 16
  }).map(nameOf)
  expect(drawn.join() === all.join(), `these buttons are pictures easy to press: ${all.join(', ')}`, drawn.join(', '))
  if (drawn.join() !== all.join()) return screen.close()

  // The dot that says that something is not saved, besides the name of the button.
  const dots = () => [...button(screen.state.project!.unsaved ? 'Salvar · Alterações sem salvar' : 'Salvar').querySelectorAll('*')]
    .filter(element => !element.closest('svg')).map(element => element.getBoundingClientRect())
    .filter(({ width, height }) => width >= 6 && width <= 12 && height === width).length
  expect(!dots(), 'Salvar has no dot with nothing to save', dots())
  screen.show({ project: { ...project, unsaved: true } })
  expect(dots() === 1, 'Salvar has a dot with something to save', dots())
  screen.show(calm)

  // The names. Nothing here depends on how they fade in, so they come at once. In a real page this comes from the system.
  const { style } = document.documentElement
  style.setProperty('--motion-fast', '0s')
  const tips = () => [...document.querySelectorAll<HTMLElement>('[role="tooltip"]')]
    .filter(tip => words(tip) && tip.checkVisibility({ opacityProperty: true, visibilityProperty: true }))
  const shown = () => tips().map(words).join(' | ')
  const soon = async (ok: () => boolean) => { for (let i = 0; i < 60 && !ok(); ++i) await pass(10) }
  let under: Element | undefined
  /** Takes the mouse, or a finger, to an element or out of everything. */
  function go(to?: Element, by = 'mouse') {
    const from = under
    under = to
    const tell = (at: Element | undefined, kind: string, other?: Element) => {
      const { x, y } = to ? middle(to) : { x: 0, y: 0 }
      const where = { bubbles: true, cancelable: true, clientX: x, clientY: y, relatedTarget: other ?? document.body }
      at?.dispatchEvent(new PointerEvent('pointer' + kind, { ...where, pointerId: 1, pointerType: by, isPrimary: true }))
      if (by === 'mouse') at?.dispatchEvent(new MouseEvent('mouse' + kind, where))
    }
    tell(from, 'out', to)
    tell(to, 'over', from)
    tell(to, 'move')
  }
  function arrive(at: HTMLElement) {
    press('Tab')
    focusOn(at)
    // A window behind the others, as in the CI, gives the focus without telling the page.
    if (!document.hasFocus()) at.dispatchEvent(new FocusEvent('focusin', { bubbles: true }))
  }
  function click(button: HTMLElement) {
    go(button)
    pointer('pointerdown', middle(button))
    pointer('pointerup', middle(button))
  }
  async function tells(name: string, wanted: string, how: string) {
    // The name of the button before may say the same.
    await pass(20)
    await soon(() => shown() === wanted)
    expect(shown() === wanted, `${how} on "${name}", the screen shows "${wanted}"`, shown() || 'nothing')
    const wrong = tips()[0] && problem(tips()[0], button(name))
    expect(!wrong, `${how} on "${name}", its name is whole and right by it`, wrong)
  }
  async function quiet(when: string) {
    await soon(() => !tips().length)
    expect(!tips().length, `${when}, no name is left on the screen`, shown())
  }
  const tipOf = (name: string) => name.replace(/^(Remover) .*/, '$1')

  for (const name of [...all, 'Voltar ao começo', 'Pausar', 'Próxima']) {
    arrive(button(name))
    await tells(name, tipOf(name), 'with the keyboard')
  }
  for (const name of ['Projeto', 'Refazer', 'Remover Pulso']) {
    go(button(name))
    await tells(name, tipOf(name), 'with the mouse')
  }
  press('Escape')
  await quiet('after Esc')
  go()
  focusOn(null)
  screen.show({ project: { ...project, unsaved: true }, blocked, queue: scenes.refused.state.queue.map(({ transition: _, ...song }) => song) })
  arrive(button('Salvar · Alterações sem salvar'))
  await tells('Salvar · Alterações sem salvar', 'Salvar · Alterações sem salvar', 'with the keyboard')
  // The reason takes the place of the name.
  for (const [name, reason] of [['Desfazer', blocked.undo!], ['Refazer', blocked.redo!],
    ['Remover Brisa', screen.state.queue[0].blocked!]] as const) {
    arrive(button(name))
    await tells(name, reason, 'with the keyboard')
    focusOn(null)
    go(button(name))
    await tells(name, reason, 'with the mouse')
    go()
  }
  await quiet('after the mouse leaves')
  screen.asked()
  click(button('Desfazer'))
  expect(!screen.asked().length, 'a blocked button asks for nothing', 'a request')
  go()
  focusOn(null)
  screen.show(calm)

  // The bar of the song has no name to show, but it says why it waits, also when that starts under the mouse.
  const bar = () => part('[role="slider"]')
  go(bar())
  await pass(300)
  expect(!shown(), 'the bar shows nothing while it can be used', shown())
  screen.show(scenes.mixing.state)
  const waiting = 'Espere a troca terminar para avançar ou voltar.'
  await soon(() => shown() === waiting)
  expect(shown() === waiting && !problem(tips()[0], bar()), `the bar shows "${waiting}" as soon as it waits`, shown() || 'nothing')
  screen.show(calm)
  await quiet('after the bar can be used again')
  go()

  // It never gets in the way.
  let seen = ''
  const watch = async (ms: number) => { for (let i = 0; i < ms / 20; ++i) { seen ||= shown(); await pass(20) } }
  go(button('Salvar'))
  await watch(60)
  go()
  click(button('Salvar'))
  go()
  go(button('Adicionar pasta'), 'touch')
  pointer('pointerdown', middle(button('Adicionar pasta')), { by: 'touch' })
  pointer('pointerup', middle(button('Adicionar pasta')), { by: 'touch' })
  await watch(500)
  expect(!seen, 'a mouse that only passes, a click and a finger leave no name on the screen', seen)
  go(undefined, 'touch')
  const asked = screen.asked().map(({ type }) => type).join()
  expect(asked === 'saveProject,addFolder', 'the icons ask for what their names say', asked)
  go(button('Remover Brisa'))
  await soon(() => tips().length > 0)
  screen.show({ queue: calm.queue.slice(1) })
  under = undefined
  await quiet('after the song under the mouse left the queue')

  screen.show(calm)
  go(button('Salvar'))
  await soon(() => tips().length > 0)
  pointer('pointerdown', middle(button('Salvar')))
  await quiet('after pressing the button')
  pointer('pointerup', middle(button('Salvar')))
  go()
  screen.asked()

  // The menu of the project.
  screen.show(calm)
  const item = (name: string) => buttons(header).find(button => words(button) === name)
  arrive(button('Projeto'))
  await soon(() => tips().length > 0)
  // As Enter does.
  button('Projeto').click()
  await soon(() => !tips().length)
  expect(!tips().length && ['Novo projeto', 'Salvar como…'].every(name => {
    const { x, y } = item(name) ? middle(item(name)!) : { x: -1, y: -1 }
    return item(name)?.contains(document.elementFromPoint(x, y))
  }), 'the open menu shows Novo projeto and Salvar como…, written and with nothing over them', [words(header), shown()])
  press('Escape')
  await pass(20)
  expect(!item('Salvar como…') && document.activeElement === button('Projeto'), 'Esc closes the menu and goes back to its button',
    [words(header), document.activeElement?.tagName])
  click(button('Projeto'))
  await soon(() => !!item('Salvar como…'))
  if (item('Salvar como…')) click(item('Salvar como…')!)
  await pass(20)
  const chosen = screen.asked().map(({ type }) => type).join()
  expect(chosen === 'saveProjectAs' && !item('Salvar como…'), 'Salvar como… asks for that and closes the menu', [chosen, words(header)])
  go()
  await watch(300)
  expect(!seen, 'choosing in the menu with the mouse leaves no name on the screen', seen)
  focusOn(null)
  screen.close()
  await testList(expect, go, tips)
  style.removeProperty('--motion-fast')
}

/** All of it can be read: inside the window, over everything else, and next to its button without covering it. */
function problem(tip: HTMLElement, button: Element) {
  const { left, right, top, bottom } = tip.getBoundingClientRect(), of = button.getBoundingClientRect()
  const x = (left + right) / 2, y = (top + bottom) / 2
  tip.style.pointerEvents = 'auto'
  const hidden = [[left + 3, y], [right - 3, y], [x, top + 3], [x, bottom - 3]]
    .filter(([x, y]) => !tip.contains(document.elementFromPoint(x, y))).length
  tip.style.removeProperty('pointer-events')
  const gap = Math.max(top - of.bottom, of.top - bottom), beside = left < of.right && right > of.left
  return hidden ? `${hidden} of its 4 sides are hidden` : gap < 0 || gap > 12 || !beside ? `${Math.round(gap)} px away` : ''
}

/** With many songs, and in a narrow window. */
async function testList(expect: Expect, go: (to?: Element) => void, tips: () => HTMLElement[]) {
  let drawn = 0
  const hundred = manySongs(100)
  const queue = hundred.queue.map((song, i) => i ? { ...song, get name() { ++drawn; return song.name } } : song)
  const screen = open({ ...hundred, queue })
  const row = (i: number) => screen.place.querySelector(`li[data-song="song-${i}"]`)!
  const remove = (i: number) => row(i).querySelector('[data-remove]')!
  expect(drawn >= 99, 'the test counts the rows that are drawn', drawn)
  drawn = 0
  go(remove(1))
  for (let i = 0; i < 60 && !tips().length; ++i) await pass(10)
  expect(tips().length === 1 && drawn <= 2, 'the name of one button draws no other row', [tips().length, drawn])
  let list = row(0).parentElement!
  while (!/auto|scroll/.test(getComputedStyle(list).overflowY)) list = list.parentElement!
  list.scrollTop = 60
  await pass(100)
  const away = tips().map(tip => Math.abs(tip.getBoundingClientRect().top - remove(1).getBoundingClientRect().bottom))
  expect(away.every(px => px <= 12), 'when the list scrolls, the name goes with its button or away', away)
  list.scrollTop = 600
  for (let i = 0; i < 60 && tips().length; ++i) await pass(10)
  expect(!tips().length, 'a button out of sight has no name on the screen', tips().length)
  go()
  list.scrollTop = 0

  // The last button in the window has no room below for its name.
  const below = (i: number) => remove(i).getBoundingClientRect().bottom - (innerHeight - 4)
  const last = hundred.queue.findIndex((_, i) => below(i) > 0)
  list.scrollTop += Math.ceil(below(last))
  go(remove(last))
  for (let i = 0; i < 60 && !tips().length; ++i) await pass(10)
  const wrong = tips()[0] ? problem(tips()[0], remove(last)) : 'nothing'
  expect(!wrong, 'at the end of the window, the name is whole and right by its button', wrong)
  go()
  list.scrollTop = 0

  // The first version has no transition in the row, so nothing takes the place of the ring.
  const reading = { ...scenes.playing.state.queue[0], id: 'song-1', transition: undefined, ready: false, reading: { progress: 0.4 } }
  const time = () => [...row(1).querySelectorAll('.number')].at(-1)!.getBoundingClientRect().left
  screen.show({ queue: [queue[0], reading] })
  const before = time()
  screen.show({ queue: [queue[0], { ...reading, ready: true }] })
  expect(Math.abs(time() - before) <= 1, 'the time of a song stays when it is ready', time() - before)

  Object.assign(screen.place.style, { right: 'auto', width: '360px' })
  screen.show({ ...manySongs(4, true), blocked: scenes.refused.state.blocked,
    project: { name: 'A mixagem da festa de aniversário que começa às dez da noite', unsaved: true, saving: true, opens: true } })
  const wide = [screen.place.querySelector('.room')!, list].map(({ scrollWidth, clientWidth }) => scrollWidth - clientWidth)
  const cut = [...screen.place.querySelectorAll('button')].filter(button => button.checkVisibility())
    .filter(button => { const { left, right } = button.getBoundingClientRect(); return left < 0 || right > 360 }).length
  expect(wide.every(px => px <= 0) && !cut, 'in a window of 360 px with long names, every button fits', [wide, cut])
  screen.close()
}
