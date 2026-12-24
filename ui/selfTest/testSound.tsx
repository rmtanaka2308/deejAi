// The bars with songs that the engine plays (RF-30), all the way from the file to the drawing. It needs the program of
// app/tests/SelfTest.cpp, which has an engine and a sound device that nobody hears.
import { createRoot } from 'react-dom/client'
import { LiveRoom } from '../room/LiveRoom'
import { button, motion, pass, soon, type Expect } from './openRoom'
import { framesDuring, picture } from './testBars'
import { pointer } from './testScreen'

/**
 * The folder has two songs. Sobe has 10 seconds: 4 of a very low sound and 6 of a very high one. Meio has only a sound
 * in between. They change in the last 3 seconds of Sobe.
 */
export async function testSound(expect: Expect) {
  motion(true)
  const place = document.body.appendChild(document.createElement('div'))
  Object.assign(place.style, { position: 'fixed', inset: '0' })
  const root = createRoot(place)
  root.render(<LiveRoom />)
  const player = () => place.querySelector<HTMLElement>('[aria-label="Reprodução"]') ?? place
  const look = () => picture({ player: player() })
  const press = (name: string) => button(place, name)?.click()
  /** How high the bars of the low, of the middle and of the high sounds are, from the floor and from the ceiling. */
  const heights = () => {
    const { floor, ceiling } = look()
    return { floor: [floor(0, 0.15), floor(0.2, 0.7), floor(0.8)], ceiling: [ceiling(0, 0.15), ceiling(0.2, 0.7), ceiling(0.8)] }
  }
  /** Only the bars of one of the three places are up. */
  const only = (bars: number[], which: number, least = 0.3) => bars.every((height, i) => i === which ? height > least : height < 0.05)

  try {
    await soon(() => !!button(place, 'Adicionar pasta'))
    press('Adicionar pasta')
    // The length only shows when a song was read.
    await soon(() => player().innerText.includes('Sobe') && place.innerText.includes('00:08'), 10000)
    press('Tocar')
    await soon(() => !!look().canvas)
    if (!look().canvas) return expect(false, 'the player has bars, in a canvas', player().innerText)
    await soon(() => only(heights().floor, 0))
    expect(only(heights().floor, 0), 'a low sound moves the bars on the left only', heights())

    const bar = place.querySelector('[role="slider"]')!.getBoundingClientRect()
    const point = { x: bar.left + bar.width * 0.47, y: bar.top + bar.height / 2 }
    pointer('pointerdown', point)
    pointer('pointerup', point)
    await soon(() => only(heights().floor, 2))
    expect(only(heights().floor, 2), 'after a jump, a high sound moves the bars on the right only', heights())

    press('Pausar')
    await soon(() => look().highest() < 0.05)
    expect(look().highest() < 0.05, 'the bars fall in a pause', heights())
    let frames = 1
    for (let i = 0; frames && i < 20; ++i) frames = await framesDuring(() => pass(100))
    expect(!frames, 'in a pause, after the bars fell, nothing is drawn', `${frames} frames in 0.1 s`)

    press('Tocar')
    await soon(() => player().innerText.includes('→'), 6000)
    const both = () => only(heights().ceiling, 2, 0.1) && only(heights().floor, 1, 0.1)
    await soon(both)
    expect(both(), 'during a change, each song has its own bars, on its own side', heights())
    await soon(() => !player().innerText.includes('→'), 6000)
    await soon(() => only(heights().floor, 1) && look().ceiling() < 0.05)
    expect(only(heights().floor, 1) && look().ceiling() < 0.05, 'after a change, only the new song has bars', heights())
  } finally {
    // The program goes on with an empty Sala, and what was heard can only be undone in a pause.
    press('Pausar')
    for (let i = 0; i < 50 && !place.innerText.includes('Comece com suas músicas'); ++i) {
      press('Desfazer')
      await pass(50)
    }
    root.unmount()
    place.remove()
    motion()
  }
}
