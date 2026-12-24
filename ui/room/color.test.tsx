import { renderToStaticMarkup } from 'react-dom/server'
import { afterEach, expect, it, vi } from 'vitest'
import { manySongs } from './scenes'

afterEach(() => vi.unstubAllGlobals())

/** What the page keeps while the app is open, also when it loads again. */
function session(): Pick<Storage, 'getItem' | 'setItem'> {
  const kept = new Map<string, string>()
  return { getItem: name => kept.get(name) ?? null, setItem: (name, value) => void kept.set(name, value) }
}

/** Loads the page from nothing and plays 5 songs. Gives what each one paints in the player. */
async function load(storage: object) {
  vi.stubGlobal('sessionStorage', storage)
  vi.resetModules()
  const { Room } = await import('./Room')
  const { queue, playback, ...rest } = manySongs(5)
  return queue.map((song, i) => {
    const state = { ...rest, playback: { ...playback!, song }, queue: queue.slice(i + 1) }
    const [, player] = renderToStaticMarkup(<Room state={state} act={() => {}} />).split('aria-label="Reprodução"')
    return player.split('</section>')[0].match(/style="[^"]*"/)?.[0]
  })
}

it('keeps the color of each song when the page loads again, and draws others the next time the app opens', async () => {
  const today = session()
  const colors = await load(today)
  expect(colors).not.toContain(undefined)
  expect(await load(today)).toEqual(colors)
  expect(await load(session())).not.toEqual(colors)
})

it('still gives each song a color when the page cannot keep anything', async () => {
  const refuses = () => { throw new Error('Not allowed') }
  for (const storage of [{ getItem: refuses, setItem: refuses }, { getItem: () => '{"broken', setItem() {} }])
    expect(await load(storage)).not.toContain(undefined)
})
