import { renderToStaticMarkup } from 'react-dom/server'
import { expect, it } from 'vitest'
import { Picture, room, start } from './Picture'
import type { TransitionType } from './state'

type Point = { x: number, y: number }
type Curve = { from: Point, c1: Point, c2: Point, to: Point }

/** The `d` of each path of one class in the drawing. */
function drawn(html: string, name: string) {
  return [...html.matchAll(new RegExp(`class="${name}" d="([^"]*)"`, 'g'))].map(([, d]) => d)
}

/** The lines of the type as the component draws them, in viewBox units. */
function linesOf(type: TransitionType, length: number) {
  const html = renderToStaticMarkup(<Picture type={type} length={length} />)
  return { out: drawn(html, 'edge-out'), into: drawn(html, 'edge-into') }
}

/** Follows a path of straight lines and cubic curves, also returning the curves to check their ends. */
function parse(d: string) {
  const tokens = d.match(/[A-Z]|-?\d+(?:\.\d+)?/g) ?? []
  const points: Point[] = [], curves: Curve[] = []
  let x = 0, y = 0, i = 0
  const take = () => Number(tokens[i++])
  while (i < tokens.length) {
    const command = tokens[i++]
    if (command === 'M' || command === 'L') {
      x = take(); y = take(); points.push({ x, y })
    } else if (command === 'H') {
      x = take(); points.push({ x, y })
    } else if (command === 'V') {
      y = take(); points.push({ x, y })
    } else if (command === 'C') {
      const from = { x, y }
      const c1 = { x: take(), y: take() }, c2 = { x: take(), y: take() }, to = { x: take(), y: take() }
      curves.push({ from, c1, c2, to })
      for (let step = 1; step <= 50; ++step) {
        const t = step / 50, u = 1 - t
        points.push({
          x: u * u * u * from.x + 3 * u * u * t * c1.x + 3 * u * t * t * c2.x + t * t * t * to.x,
          y: u * u * u * from.y + 3 * u * u * t * c1.y + 3 * u * t * t * c2.y + t * t * t * to.y,
        })
      }
      x = to.x; y = to.y
    } else {
      throw new Error(`Unexpected path command: ${command}`)
    }
  }
  return { points, curves }
}

it('draws the bass swap like the sound: next rises to the middle, current falls after it', () => {
  const top = 8, upperFloor = 50, bassTop = 58, floor = 100
  for (const length of [0.25, 0.5, 1]) {
    const a = start, b = start + room * length, middle = (a + b) / 2
    const { out, into } = linesOf('bassSwap', length)
    expect(out).toHaveLength(2)
    expect(into).toHaveLength(2)
    const upperOut = parse(out[0]), upperInto = parse(into[0])
    const lowerOut = parse(out[1]), lowerInto = parse(into[1])

    // The next song rises from silence and reaches full volume at the middle, where it stays.
    expect(upperInto.points[0]).toEqual({ x: a, y: upperFloor })
    expect(upperInto.points.some(({ x, y }) => x === middle && y === top)).toBe(true)
    expect(upperInto.points.every(({ y }, i) => i === 0 || y <= upperInto.points[i - 1].y + 1e-9)).toBe(true)
    expect(upperInto.points.filter(({ x }) => x >= middle).every(({ y }) => Math.abs(y - top) < 1e-9)).toBe(true)

    // The current song stays whole until the middle, then falls to silence at the end of the swap.
    expect(upperOut.points.filter(({ x }) => x <= middle).every(({ y }) => Math.abs(y - top) < 1e-9)).toBe(true)
    expect(upperOut.points.some(({ x, y }) => x > middle && y > top)).toBe(true)
    expect(upperOut.points.every(({ y }, i) => i === 0 || y >= upperOut.points[i - 1].y - 1e-9)).toBe(true)
    expect(upperOut.points.at(-1)).toEqual({ x: b, y: upperFloor })

    // Both curves leave or arrive at the middle without a break.
    expect(upperOut.curves).toHaveLength(1)
    expect(upperOut.curves[0].from).toEqual({ x: middle, y: top })
    expect(upperOut.curves[0].c1.y).toBe(top)
    expect(upperInto.curves).toHaveLength(1)
    expect(upperInto.curves[0].to).toEqual({ x: middle, y: top })
    expect(upperInto.curves[0].c2.y).toBe(top)

    // Below, the bass still swaps at once, in the middle.
    expect(lowerOut.points).toEqual([{ x: 0, y: bassTop }, { x: middle, y: bassTop }, { x: middle, y: floor }])
    expect(lowerInto.points).toEqual([{ x: middle, y: floor }, { x: middle, y: bassTop }, { x: 100, y: bassTop }])
  }
})

it('keeps the other transitions and the bass part of the swap unchanged', () => {
  for (const length of [0.25, 0.5, 1]) {
    const a = start, b = start + room * length, width = b - a, middle = (a + b) / 2
    expect(linesOf('crossfade', length)).toEqual({
      out: [`M0 8 H${a} C${middle} 8 ${middle} 100 ${b} 100`],
      into: [`M${a} 100 C${middle} 100 ${middle} 8 ${b} 8 H100`],
    })
    expect(linesOf('fade', length)).toEqual({
      out: [`M0 8 H${a} C${a + width * 0.3} 8 ${a + width * 0.3} 100 ${a + width * 0.6} 100`],
      into: [`M${a + width * 0.2} 100 L${b} 40 V8 H100`],
    })
    expect(linesOf('cut', length)).toEqual({
      out: [`M0 8 H${start + room * 0.5} V100`],
      into: [`M${start + room * 0.5} 100 V8 H100`],
    })
    expect(linesOf('bassSwap', length).out[1]).toBe(`M0 58 H${middle} V100`)
    expect(linesOf('bassSwap', length).into[1]).toBe(`M${middle} 100 V58 H100`)
  }
})
