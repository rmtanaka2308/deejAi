// Draws the screen without a browser and keeps the props of each control, so a test can press it.
// It proves what a button asks for, not where the focus goes: that needs a real page.
import { renderToStaticMarkup } from 'react-dom/server'
import { expect, vi } from 'vitest'
import { Room } from './Room'
import type { RoomAction, RoomState } from './state'

type Made = { type: unknown, props: Record<string, any> }
const made = vi.hoisted(() => [] as Made[])
vi.mock('react/jsx-dev-runtime', async load => {
  const real = await load<{ jsxDEV: (...args: any[]) => unknown }>()
  return {
    ...real,
    jsxDEV(type: unknown, props: Made['props'], ...rest: unknown[]) {
      made.push({ type, props })
      return real.jsxDEV(type, props, ...rest)
    },
  }
})

function words(node: any): string {
  if (Array.isArray(node)) return node.map(words).join('')
  if (typeof node === 'string' || typeof node === 'number') return String(node)
  return node?.props && !node.props['aria-hidden'] ? words(node.props.children) : ''
}

/** Visible text, with a single space between pieces. */
export const text = (html: string) => html.replace(/<[^>]+>/g, ' ').replace(/\s+/g, ' ').replace(/ ([.,:])/g, '$1').trim()

export function show(state: RoomState) {
  made.length = 0
  const actions: RoomAction[] = []
  const html = renderToStaticMarkup(<Room state={state} act={action => actions.push(action)} />)
  const buttons = made.filter(({ type }) => type === 'button')
    .map(({ props }) => ({ props, name: (props['aria-label'] ?? words(props.children)).trim() as string }))
  function button(name: string | RegExp) {
    const found = buttons.filter(b => typeof name === 'string' ? b.name === name : name.test(b.name))
    expect(found, 'buttons called ' + name + ' among: ' + buttons.map(b => b.name).join(' | ')).toHaveLength(1)
    return found[0]
  }
  const names = (html.replace(/<(\w+)[^>]*aria-hidden="true"[^]*?<\/\1>/g, '').match(/<button[^]*?<\/button>/g) ?? [])
    .map(button => /^[^>]*aria-label="([^"]*)"/.exec(button)?.[1] ?? text(button))
  const page = made.find(({ props }) => /^room\b/.test(props.className))!.props
  return {
    html, text: text(html), buttons, button,
    /** What the buttons are called, in the order of the page. */
    names,
    /** The actions asked for when something with these types comes in over the page. */
    dragIn(types: string[]) {
      actions.length = 0
      page.onDragEnter?.({ dataTransfer: { types }, preventDefault() {} })
      return [...actions]
    },
    /** The actions one click asks for. */
    click(name: string | RegExp) {
      actions.length = 0
      button(name).props.onClick?.({})
      return [...actions]
    },
    /** The text a control points to as its explanation. */
    explanation(name: string | RegExp) {
      const id = button(name).props['aria-describedby']
      return id ? text(html.split(`id="${id}"`)[1]?.replace(/^[^>]*>/, '').split('</')[0] ?? '') : ''
    },
  }
}
