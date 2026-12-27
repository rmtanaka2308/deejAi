// Draws the screen without a browser and keeps the props of each control, so a test can press it.
// It proves what a button asks for, not where the focus goes: that needs a real page.
import { renderToStaticMarkup } from 'react-dom/server'
import { expect, vi } from 'vitest'
import { VersionQuestion } from '../components/VersionQuestion'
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

// The real one draws only in a browser. Where the focus goes and what Esc does there is in ui/selfTest.
vi.mock('../components/AlertDialog', () => ({
  AlertDialog: ({ open, children }: Record<string, any>) => open ? <>{children}</> : null,
  AlertDialogContent: ({ children }: Record<string, any>) => <div role="alertdialog">{children}</div>,
  AlertDialogTitle: ({ children }: Record<string, any>) => <h2>{children}</h2>,
  AlertDialogDescription: ({ children }: Record<string, any>) => <section>{children}</section>,
  AlertDialogFooter: ({ children }: Record<string, any>) => <div>{children}</div>,
  AlertDialogCancel: ({ children, onClick }: Record<string, any>) =>
    <button type="button" data-closes onClick={onClick}>{children}</button>,
}))

function words(node: any): string {
  if (Array.isArray(node)) return node.map(words).join('')
  if (typeof node === 'string' || typeof node === 'number') return String(node)
  return node?.props && !node.props['aria-hidden'] ? words(node.props.children) : ''
}

/** The buttons that change songs tell their two ways. */
export const next = 'Próxima. Duas vezes, com transição.'
export const playNow = (song: string) => `Tocar ${song} agora. Duas vezes, com transição.`

/** All the text, with a single space between pieces. Some of it is only for who hears the screen. */
export const text = (html: string) => html.replace(/<[^>]+>/g, ' ').replace(/\s+/g, ' ').replace(/ ([.,:])/g, '$1').trim()

/** The question about the version to open. Without a question, `title` is empty. */
export function askVersion(project: RoomState['project']) {
  made.length = 0
  const actions: RoomAction[] = []
  const html = renderToStaticMarkup(<VersionQuestion project={project} act={action => actions.push(action)} />)
  const buttons = made.filter(({ type }) => type === 'button').map(({ props }) => ({ props, name: words(props.children).trim() }))
  const close = () => made.find(({ props }) => 'onOpenChange' in props)?.props.onOpenChange(false)
  return {
    title: text(/<h2>([^]*?)<\/h2>/.exec(html)?.[1] ?? ''),
    /** What a screen reader says after the title. */
    description: text(/<section>([^]*?)<\/section>/.exec(html)?.[1] ?? ''),
    names: buttons.map(({ name }) => name),
    /** The actions one click asks for. */
    click(name: string) {
      actions.length = 0
      const found = buttons.filter(button => button.name === name)
      expect(found, 'buttons called ' + name).toHaveLength(1)
      found[0].props.onClick?.({})
      if ('data-closes' in found[0].props) close()
      return [...actions]
    },
    escape() {
      actions.length = 0
      close()
      return [...actions]
    },
  }
}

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
  // What a person sees, without the words that only a screen reader finds.
  const player = html.split('aria-label="Reprodução">')[1]?.split('</section>')[0] ?? ''
  const page = made.find(({ props }) => /^room\b/.test(props.className))!.props
  const described = (id?: string) => id ? text(html.split(`id="${id}"`)[1]?.replace(/^[^>]*>/, '').split('</')[0] ?? '') : ''
  return {
    html, text: text(html), buttons, button,
    /** What the buttons are called, in the order of the page. */
    names,
    /** Everything a screen reader says, with the names of the buttons that have only a drawing. */
    heard: [text(html), ...buttons.map(({ name }) => name)].join(' '),
    /** The words of the player that are on the screen. */
    player: text(player.replace(/<(\w+)[^>]*(?:class="spoken"|hidden="")[^>]*>[^<]*<\/\1>/g, '')),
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
    /** Presses a button like click(), for what it only asks later. */
    press(name: string | RegExp) { button(name).props.onClick?.({}) },
    /** What was asked since the last time. */
    asked: () => actions.splice(0),
    /** The text a control points to as its explanation. */
    explanation(name: string | RegExp) {
      return described(button(name).props['aria-describedby'])
    },
    /** The control of the volume: what it tells, and moving it to a place from 0 to 100. */
    get volume() {
      const props = made.find(({ type, props }) => type === 'input' && props.type === 'range')?.props
      return props && { props, move(place: number) {
        actions.length = 0
        const target = { value: String(place), valueAsNumber: place }
        props.onChange({ target, currentTarget: target })
        return [...actions]
      } }
    },
    /** The bar where the person chooses a point of the song, and the text it points to. */
    get slider() {
      const props = made.find(({ props }) => props.role === 'slider')?.props
      return props && { props, explanation: described(props['aria-describedby']) }
    },
  }
}
