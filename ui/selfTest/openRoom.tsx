// Opens the Sala screen for the tests of testScreen.tsx, with a false engine that only does what is asked.
import { useEffect, useLayoutEffect } from 'react'
import { flushSync } from 'react-dom'
import { createRoot } from 'react-dom/client'
import { disableRemoteCoversForTests } from '../room/covers'
import { Room } from '../room/Room'
import { preview } from '../room/rules'
import type { RoomAction, RoomState } from '../room/state'

disableRemoteCoversForTests()

/** `what` says what should happen, and `got` what happened instead. Someone reads both in a log, without the screen. */
export type Expect = (ok: boolean, what: string, got: unknown) => void

/**
 * What a person does while React draws: `drawn` when the page has just changed, and `settled` after the effects that
 * React leaves for later. A slow computer opens this gap by itself, sometimes.
 */
type Meanwhile = { drawn?: () => void, settled?: () => void }
function Meanwhile({ drawn, settled }: Meanwhile) {
  useLayoutEffect(() => { drawn?.() }, [drawn])
  useEffect(() => { settled?.() }, [settled])
  return null
}

export const pass = (ms: number) => new Promise(done => setTimeout(done, ms))
/** Waits until something is true, and gives up long after a slow machine would. What did not happen is told by who asked. */
export async function soon(ok: () => boolean, ms = 3000) {
  for (const end = performance.now() + ms; !ok() && performance.now() < end;) await pass(10)
}

/** Waits until the page was drawn so many times, however long it takes. */
export async function frames(count: number) {
  while (count--) await new Promise(requestAnimationFrame)
}

/** `levels` gives the strength of each bar of a song now, in dB above silence, or nothing while it is on its way. */
export function open(first: RoomState, levels?: (songId: string) => Float32Array | undefined) {
  let state = first
  const place = document.body.appendChild(document.createElement('div'))
  // As in the app, where the Sala is all there is in the window. The page of the self-test has a few words over it.
  Object.assign(place.style, { position: 'fixed', inset: '0' })
  const root = createRoot(place)
  const actions: RoomAction[] = []
  function act(action: RoomAction) {
    actions.push(action)
    const { playback } = state
    if (action.type === 'seek' && playback) show({ playback: { ...playback, position: action.seconds } })
    if (action.type === 'moveSong') setTimeout(() => show({ queue: preview(state.queue, action).songs }), 10)
  }
  function show(change: Partial<RoomState>, meanwhile?: Meanwhile) {
    state = { ...state, ...change }
    // After the Sala, because the effects run in this order.
    flushSync(() => root.render(<><Room state={state} act={act} levels={levels} /><Meanwhile {...meanwhile} /></>))
  }
  show({})
  return {
    place, show,
    get state() { return state },
    /** The part of the screen that shows what is playing. */
    get player() { return place.querySelector<HTMLElement>('[aria-label="Reprodução"]')! },
    /** What was asked since the last time. */
    asked: () => actions.splice(0),
    close() { root.unmount(); place.remove() },
  }
}

/** Shows the Sala in a window of this size, inside this one, for what depends on the width. Its styles are the ones of the app. */
export function openIn(width: number, height: number, state: RoomState) {
  const frame = document.body.appendChild(document.createElement('iframe'))
  Object.assign(frame.style, { position: 'fixed', left: '0', top: '0', width: width + 'px', height: height + 'px', border: '0' })
  const page = frame.contentDocument!
  // The page of the app refuses a <style>, also in here (Content-Security-Policy in index.html).
  const styles = new (frame.contentWindow as Window & typeof globalThis).CSSStyleSheet()
  styles.replaceSync([...document.styleSheets].flatMap(sheet => [...sheet.cssRules]).map(rule => rule.cssText).join('\n'))
  page.adoptedStyleSheets = [styles]
  page.documentElement.style.cssText = document.documentElement.style.cssText
  page.body.style.margin = '0'
  const root = createRoot(page.body.appendChild(page.createElement('div')))
  const show = (state: RoomState) => flushSync(() => root.render(<Room state={state} act={() => {}} />))
  show(state)
  return { page, show, close() { root.unmount(); frame.remove() } }
}

/** In a real page these come from the system, which some machines of the CI set to less motion. */
export function motion(on?: boolean) {
  const { style } = document.documentElement
  for (const [name, usual] of [['--motion-fast', '140ms ease-out'], ['--motion-settle', '320ms ease-out']])
    if (on === undefined) style.removeProperty(name)
    else style.setProperty(name, on ? usual : '0s')
}

const dot = Object.assign(document.createElement('canvas'), { width: 1, height: 1 }).getContext('2d', { willReadFrequently: true })!
/** Any color of the page as red, green and blue, from 0 to 255. */
export function rgb(color: string) {
  dot.clearRect(0, 0, 1, 1)
  dot.fillStyle = color
  dot.fillRect(0, 0, 1, 1)
  return [...dot.getImageData(0, 0, 1, 1).data].slice(0, 3)
}
/** How far two colors are, in the channel where they differ most. */
export const apart = (one: number[], other: number[]) => Math.max(...one.map((value, i) => Math.abs(value - other[i])))

const shown = (element: Element) => element.checkVisibility({ opacityProperty: true, visibilityProperty: true })
/** The element on the screen with exactly this text. */
export const withText = (inside: Element, text: string) =>
  [...inside.querySelectorAll<HTMLElement>('*')].filter(shown).filter(({ textContent }) => textContent!.trim() === text).at(-1)
export const button = (inside: Element, name: string) => [...inside.querySelectorAll('button')].filter(shown)
  .find(({ ariaLabel, textContent }) => (ariaLabel ?? textContent!).includes(name))
/** The color of the song that plays, which the progress line shows. */
export const songColor = (player: Element) => rgb(getComputedStyle(player.querySelector('[role="slider"]')!).color)
