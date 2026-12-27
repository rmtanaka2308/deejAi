import type { TransitionType } from './state'

/**
 * Where the change starts, and how much of the width the longest duration takes, in %. The sum is where the line of the
 * limit is (room.css).
 */
export const start = 14, room = 40

/** The loudest and the most silent places, from the top. The bass has a part of its own, under a small gap. */
const top = 8, floor = 100, upperFloor = 50, bassTop = 58

/**
 * The volume of the two songs along the transition: the one that leaves is dashed, with a faint shade, and the one that
 * enters is solid. `length` goes from 0 to 1. It is only an idea of the sound. The words of the editor say the same,
 * so a screen reader skips it.
 */
export function Picture({ type, length }: { type: TransitionType, length: number }) {
  const a = start, b = start + room * (type === 'cut' ? 0.5 : length), width = b - a, middle = (a + b) / 2
  const crossing = (floor: number) => ({
    out: `M0 ${top} H${a} C${middle} ${top} ${middle} ${floor} ${b} ${floor}`,
    into: `M${a} ${floor} C${middle} ${floor} ${middle} ${top} ${b} ${top} H100`,
  })
  const atOnce = (x: number, top: number) => ({ out: `M0 ${top} H${x} V${floor}`, into: `M${x} ${floor} V${top} H100` })
  const lines = {
    crossfade: [crossing(floor)],
    // Above, the next song rises to full volume at the middle while the current stays whole, then the current falls to
    // the end. Below, only the bass changes, at once.
    bassSwap: [{
      out: `M0 ${top} H${middle} C${middle + width / 4} ${top} ${b - width / 4} ${upperFloor} ${b} ${upperFloor}`,
      into: `M${a} ${upperFloor} C${a + width / 4} ${upperFloor} ${middle - width / 4} ${top} ${middle} ${top} H100`,
    }, atOnce(middle, bassTop)],
    // The bass of the next song only enters at the end.
    fade: [{
      out: `M0 ${top} H${a} C${a + width * 0.3} ${top} ${a + width * 0.3} ${floor} ${a + width * 0.6} ${floor}`,
      into: `M${a + width * 0.2} ${floor} L${b} 40 V${top} H100`,
    }],
    cut: [atOnce(b, top)],
  }[type]
  return <svg className="picture" viewBox="0 0 100 100" preserveAspectRatio="none" aria-hidden="true">
    {lines.map(({ out, into }, i) => {
      const bottom = lines[i + 1] ? upperFloor : floor
      return <g key={i}>
        <path className="shade-out" d={`${out} V${bottom} H0 Z`} /><path className="shade-into" d={`${into} V${bottom} Z`} />
        <path className="edge-out" d={out} /><path className="edge-into" d={into} />
      </g>
    })}
  </svg>
}
