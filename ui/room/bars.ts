/** How strong a song is in each bar now, from its lowest sounds to its highest, in dB above silence. */
export type Levels = Float32Array
type Sound = { id: string, color: string, color2?: string }
export type Scene = {
  playing: boolean, song: Sound
  /** In the lyrics window the spectrum doubles as an elapsed-time indicator. */
  progress?: number
  /** The song that comes in, during a change, and how much of the change has passed, from 0 to 1. */
  next?: Sound, part: number
  /** Gives nothing while the levels are on their way. */
  levels: (songId: string) => Levels | undefined
}
/** What the screen shows of a song. Everything goes from 0 to 1. */
type Voice = {
  sound: Sound
  /** The height of each bar, and its mark, which falls faster and faster. */
  size: number[], mark: number[], speed: number[]
  /** How much of the panel the song should have, and has on the screen now. None after its change, and then its bars fall. */
  share: number, space: number
  /** How far the bars are on the way from the floor to the ceiling. */
  leaving: boolean, lift: number
}

const wide = 13, gap = 3, thin = 2
/** How strong the color is behind the words, which limit it, at the floor below them, and in the marks. */
const strength = { words: 0.27, floor: 0.56, mark: 0.5 }
/** A bar starts to show at the first level, in dB, and is at the top at the second. */
const quiet = 18, loud = 56
/** How many seconds the bars take, at least, to go to another place or to take the whole panel. */
const move = 1
/** The engine tells how a change goes 10 times a second. This time, in seconds, hides the steps. */
const smooth = 0.15

const clamp = (value: number) => Math.min(1, Math.max(0, value))
/** Starts and ends slowly, so nobody sees where a movement begins. */
const gently = (way: number) => way * way * (3 - 2 * way)
const towards = (from: number, to: number, dt: number, time: number) => from + (to - from) * (1 - Math.exp(-dt / time))
/**
 * How much of the panel each song has in a change, together always 1, so one takes the place of the other. A straight
 * line, until the curves of the engine come with the state.
 */
const shares = (part: number) => [1 - part, part]
/** The part of the height that is really used. In the middle of a change there is a little air between the two songs. */
const roomy = (space: number) => space * (0.8 + 0.2 * space)
/** With less motion, the bars stand still in this shape, which is not the sound of any song. */
const calm = (i: number) => 0.3 + 0.2 * Math.sin(i * 0.35) * Math.sin(i * 0.11 + 1)

/** Draws the songs behind the words of the player, by itself, for as long as something moves. */
export function createBars(canvas: HTMLCanvasElement) {
  const pen = canvas.getContext('2d')!, css = getComputedStyle(canvas)
  let scene: Scene | undefined, still = false, frame = 0, last = 0
  /** The songs of the scene first, and then the ones that left it, until their bars fall. */
  let voices: Voice[] = []
  let words: DOMRect[] = [], wordsEnd = 1

  /** Finds the words, which have to stay easy to read over the bars. The last line has only the progress of the song. */
  function measure() {
    const { left, top, height } = canvas.getBoundingClientRect(), player = canvas.parentElement!
    const texts = document.createTreeWalker(player, NodeFilter.SHOW_TEXT), range = document.createRange()
    words = []
    while (texts.nextNode()) {
      range.selectNodeContents(texts.currentNode)
      const box = range.getBoundingClientRect()
      words.push(new DOMRect(box.x - left, box.y - top, box.width, box.height))
    }
    const progress = player.querySelector('.progress')
    wordsEnd = progress && height ? clamp((progress.getBoundingClientRect().top - top) / height) : 1
  }

  function clear() {
    const { clientWidth: width, clientHeight: height } = canvas, scale = devicePixelRatio
    const [w, h] = [width, height].map(size => Math.round(size * scale))
    if (canvas.width !== w || canvas.height !== h) Object.assign(canvas, { width: w, height: h })
    pen.setTransform(scale, 0, 0, scale, 0, 0)
    pen.clearRect(0, 0, width, height)
    return { width, height }
  }

  const paint = (color: string, alpha: number) => color.replace(')', ` / ${alpha})`)
  const parseOklch = (color: string) => {
    const m = /oklch\(\s*([\d.]+)\s+([\d.]+)\s+([\d.]+)/.exec(color)
    return m ? { l: Number(m[1]), c: Number(m[2]), h: Number(m[3]) } : undefined
  }
  const barTone = (c1: string, c2: string | undefined, i: number, count: number) => {
    if (!c2) return c1
    const a = parseOklch(c1), b = parseOklch(c2)
    if (!a || !b) return i < count / 2 ? c1 : c2
    const t = count > 1 ? i / (count - 1) : 0
    // Smooth shortest-arc hue interpolation across all bars (no sharp split in the middle).
    const delta = ((b.h - a.h + 540) % 360) - 180
    const h = (a.h + delta * t + 360) % 360
    const l = a.l + (b.l - a.l) * t
    const c = a.c + (b.c - a.c) * t
    return `oklch(${l.toFixed(3)} ${c.toFixed(3)} ${h.toFixed(1)})`
  }
  function fill(boxes: number[][], style: string | CanvasGradient) {
    pen.beginPath()
    for (const [x, y, w, h] of boxes) pen.rect(x, y, w, h)
    pen.fillStyle = style
    pen.fill()
  }

  /** Moves each bar for `dt` seconds towards the sound of now. It jumps up and falls slowly, or it would only blink. */
  function follow({ size, mark, speed }: Voice, count: number, dt: number, levels?: Levels) {
    size.length = mark.length = speed.length = count
    let moving = false
    for (let i = 0; i < count; ++i) {
      const place = i / (count - 1) * ((levels?.length ?? 1) - 1), before = Math.floor(place)
      const low = levels?.[before] ?? 0, high = levels?.[before + 1] ?? low
      const heard = still ? calm(i) : clamp((low + (high - low) * (place - before) - quiet) / (loud - quiet))
      const was = size[i] ?? 0
      size[i] = still ? heard : towards(was, heard, dt, heard > was ? 0.03 : 0.16)
      speed[i] = size[i] >= (mark[i] ?? 0) ? 0 : speed[i] + dt * 0.9
      mark[i] = Math.max(size[i], (mark[i] ?? 0) - speed[i] * dt)
      if (mark[i] < 0.002) size[i] = mark[i] = 0
      moving ||= mark[i] > 0
    }
    return moving
  }

  function draw(dt: number) {
    const progress = scene!.progress
    const { width, height } = clear(), count = Math.max(12, Math.round(width / (progress === undefined ? wide : 5)))
    const step = width / count
    const tallest = height - 3 * thin, leaving = voices.find(voice => voice.leaving)
    let moving = false
    voices = voices.filter(voice => {
      voice.lift = still ? Number(voice.leaving) : clamp(voice.lift + (voice.leaving ? dt : -dt) / move)
      const growth = towards(voice.space, voice.share, dt, smooth) - voice.space
      voice.space = still ? voice.share : voice.space + Math.sign(growth) * Math.min(Math.abs(growth), dt / move)
      const { sound: { id, color, color2 }, size, mark, share } = voice, hanging = gently(voice.lift)
      const levels = scene!.playing && share && !still ? scene!.levels(id) : undefined
      const moves = follow(voice, count, dt, levels), stays = moves || share > 0 || (voice.leaving && voice.lift < 1)
      moving ||= moves
      if (progress !== undefined) {
        if (!stays || !voice.space) return stays
        const bars = size.map((level, i) => {
          const h = Math.max(4, level * tallest * voice.space)
          return [i * step + 1, (height - h) / 2, Math.max(1, step - 2), h]
        })
        const played = Math.round(clamp(progress) * count)
        const tone = pen.createLinearGradient(0, 0, width, 0)
        tone.addColorStop(0, color)
        tone.addColorStop(1, color2 ?? color)
        fill(bars.slice(0, played), tone)
        fill(bars.slice(played), css.color)
        return stays
      }
      // The song that comes in takes the floor as the other one leaves it.
      const free = leaving && voice !== leaving ? gently(leaving.lift) : 1, room = tallest * roomy(voice.space) * free
      // The strength only depends on the place, so a bar never changes at once.
      const fade = (tone: string, high: number, low: number) => {
        const colors = pen.createLinearGradient(0, 0, 0, height)
        colors.addColorStop(wordsEnd, paint(tone, high))
        colors.addColorStop(1, paint(tone, low))
        return colors
      }
      const tops = size.map(size => (height - size * room) * (1 - hanging))
      if (color2) {
        for (let i = 0; i < count; ++i) {
          const tone = barTone(color, color2, i, count)
          fill([[i * step + gap / 2, tops[i], step - gap, size[i] * room]], fade(tone, strength.words, strength.floor))
        }
      } else {
        fill(size.map((size, i) => [i * step + gap / 2, tops[i], step - gap, size * room]), fade(color, strength.words, strength.floor))
      }
      // Under the ceiling the marks would cross the words. On the floor they would look like a dashed border, so there
      // they fade away.
      if (still || hanging === 1) return stays
      const crosses = ([x, y, w, h]: number[]) =>
        words.some(({ left, right, top, bottom }) => x < right && x + w > left && y < bottom && y + h > top)
      if (color2) {
        for (let i = 0; i < count; ++i) {
          if (!mark[i]) continue
          const box = [i * step + gap / 2, tops[i] - (mark[i] - size[i]) * room - 2 * thin, step - gap, thin]
          const tone = barTone(color, color2, i, count)
          fill([box], crosses(box) ? paint(tone, strength.words * free * (1 - hanging)) : fade(tone, strength.mark * free * (1 - hanging), 0))
        }
      } else {
        const marks = mark.flatMap((mark, i) => mark
          ? [[i * step + gap / 2, tops[i] - (mark - size[i]) * room - 2 * thin, step - gap, thin]] : [])
        fill(marks.filter(mark => !crosses(mark)), fade(color, strength.mark * free * (1 - hanging), 0))
        fill(marks.filter(crosses), paint(color, strength.words * free * (1 - hanging)))
      }
      return stays
    })
    return moving
  }

  function tick(time: number) {
    frame = 0
    const moving = draw(last ? Math.min(0.1, (time - last) / 1000) : 0)
    last = time
    if (scene!.playing || moving) wake()
    else last = 0
  }
  function wake() {
    if (scene && !still && !frame && document.visibilityState === 'visible') frame = requestAnimationFrame(tick)
  }
  function rest() {
    cancelAnimationFrame(frame)
    frame = last = 0
  }

  const seen = () => document.visibilityState === 'visible' ? wake() : rest()
  document.addEventListener('visibilitychange', seen)
  const size = new ResizeObserver(() => {
    measure()
    // Now, or the old drawing would be seen stretched.
    if (scene) draw(0)
    wake()
  })
  size.observe(canvas)

  return {
    show(now: Scene) {
      // A canvas does not know the variables of the page.
      const resolveVar = (c: string) => c.replace(/var\((.+?)\)/g, (_, name) => css.getPropertyValue(name))
      const known = ({ id, color, color2 }: Sound) =>
        ({ id, color: resolveVar(color), ...color2 ? { color2: resolveVar(color2) } : {} })
      still = parseFloat(css.getPropertyValue('--motion-fast')) === 0
      const songs = [now.song, now.next].filter(sound => !!sound).map(known), sharing = songs.length > 1
      const before = [scene?.next, scene?.song].filter(sound => !!sound)
      // After a cut, the bars on the floor go on from where they are, with the color of the new song.
      const cut = !sharing && before.every(({ id }) => id !== now.song.id) ? before[0]?.id : undefined
      const old = [...voices]
      voices = songs.map((sound, i) => {
        // With less motion nothing moves in a change either, so each song has half.
        const share = sharing ? shares(still ? 0.5 : now.part)[i] : 1, leaving = sharing && !i
        const known = old.findIndex(voice => voice.sound.id === (cut ?? sound.id))
        const [voice] = known < 0 ? [{ size: [], mark: [], speed: [], lift: still ? Number(leaving) : 0, space: share }] : old.splice(known, 1)
        return { ...voice, sound, share, leaving }
      })
      if (!still) voices.push(...old.map(voice => ({ ...voice, share: 0 })))
      scene = now
      if (now.progress === undefined) measure()
      if (still) {
        rest()
        draw(0)
      } else wake()
    },
    stop() {
      rest()
      scene = undefined
      document.removeEventListener('visibilitychange', seen)
      size.disconnect()
    },
  }
}
