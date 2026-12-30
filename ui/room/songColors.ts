import { getCover, hueDistance, safeHue } from './covers'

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

function pickFromCover(cover: number[], last?: number): [number, number?] {
  const safe = cover.map(safeHue)
  if (last === undefined) return safe.length >= 2 ? [safe[0], safe[1]] : [safe[0]]
  if (hueDistance(safe[0], last) >= gap) return safe.length >= 2 ? [safe[0], safe[1]] : [safe[0]]
  if (safe.length >= 2 && hueDistance(safe[1], last) >= gap) return [safe[1], safe[0]]
  // Shift away from the neighbor while staying in the safe arcs.
  const shifted = draw(last)
  return safe.length >= 2 ? [shifted, safe[0]] : [shifted]
}

const oklch = (hue: number) => `oklch(var(--song-lightness) var(--song-strength) ${hue})`

/**
 * The color(s) of each song on the screen, given in the order of the queue.
 * Uses hues from the cover art when available (#269), keeping adjacent songs >= 60 deg apart.
 */
export function songColorPairs(songs: Song[], coverHues: (id: string) => number[] | undefined = id => getCover(id)?.hues) {
  const resolved = new Map<string, { color: string, color2?: string }>()
  let last: number | undefined
  let changed = false
  for (const { id } of songs) {
    const cover = coverHues(id)
    if (cover && cover.length > 0) {
      const [first, second] = pickFromCover(cover, last)
      last = first
      resolved.set(id, second !== undefined ? { color: oklch(first), color2: oklch(second) } : { color: oklch(first) })
      continue
    }
    let hue = hues.get(id)
    if (hue === undefined) {
      hue = draw(last)
      hues.set(id, hue)
      changed = true
    }
    last = hue
    resolved.set(id, { color: oklch(hue) })
  }
  if (changed) {
    try { sessionStorage.setItem(place, JSON.stringify([...hues])) } catch { /* They last until the page loads again. */ }
  }
  return ({ id }: Song) => resolved.get(id) ?? { color: oklch(hues.get(id) ?? arcs[0][0]) }
}

/** The primary color of each song on the screen, given in the order of the queue. */
export function songColors(songs: Song[]) {
  const pair = songColorPairs(songs)
  return (song: Song) => pair(song).color
}
