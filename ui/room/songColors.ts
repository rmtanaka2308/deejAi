type Song = { id: string }

// Hues in degrees of OKLCH, where the same step looks the same all around. What is left out is less than 45 degrees from
// the green of --success (170) or from the red of --danger (11), which say how something went.
const arcs = [[56, 125], [215, 326]]
/** Two songs added one after the other are at least this far. The two arcs never get closer around the circle. */
const gap = 60

// The colors last until the app closes, also when the page loads again. They are not a part of the project.
const place = 'songColors'
function read(): [string, number][] {
  try {
    const kept: unknown = JSON.parse(sessionStorage.getItem(place) ?? '[]')
    return Array.isArray(kept) ? kept.filter(([id, hue]) => typeof id === 'string' && typeof hue === 'number') : []
  } catch { return [] }
}
/** In the order they were drawn. A song that left the queue stays, because an undo may bring it back. */
const hues = new Map(read())

function draw(last?: number) {
  const free = last === undefined ? arcs
    : arcs.flatMap(([from, to]) => [[from, Math.min(to, last - gap)], [Math.max(from, last + gap), to]]).filter(([from, to]) => from < to)
  let left = Math.random() * free.reduce((sum, [from, to]) => sum + to - from, 0)
  for (const [from, to] of free) {
    if (left <= to - from) return Math.round(from + left)
    left -= to - from
  }
  return free[0][0]
}

/** The color of each song on the screen, given in the order of the queue. New ones get theirs now. */
export function songColors(songs: Song[]) {
  const fresh = songs.filter(({ id }) => !hues.has(id))
  if (fresh.length) {
    const here = new Set(songs.map(({ id }) => id))
    let last = [...hues].filter(([id]) => here.has(id)).at(-1)?.[1]
    for (const { id } of fresh) hues.set(id, last = draw(last))
    try { sessionStorage.setItem(place, JSON.stringify([...hues])) } catch { /* They last until the page loads again. */ }
  }
  return ({ id }: Song) => `oklch(var(--song-lightness) var(--song-strength) ${hues.get(id)})`
}
