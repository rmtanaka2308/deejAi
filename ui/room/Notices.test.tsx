// The buttons of a notice while React keeps the screen, as in the app. What each one asks for is in Room.test.tsx.
import { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, expect, it, vi } from 'vitest'
import { Notices } from './Notices'
import type { Notice, RoomAction } from './state'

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

/** What React asks of a page. */
const events = { addEventListener() {}, removeEventListener() {} }
const element = (tagName: string): object => ({
  ...events, nodeType: 1, tagName, ownerDocument: page, style: {},
  appendChild() {}, insertBefore() {}, removeChild() {}, setAttribute() {}, removeAttribute() {},
})
const page = {
  ...events, nodeType: 9, activeElement: null, createElement: element, createTextNode: (nodeValue: string) => ({ nodeValue }),
}

let close = () => {}
afterEach(() => {
  close()
  vi.unstubAllGlobals()
})

const added = (id: string, actions: Notice['actions'] = ['undo', 'dismiss']): Notice =>
  ({ id, tone: 'success', text: 'Mashup adicionado entre “Maré” e “Lume”.', actions })

function open(notices: Notice[]) {
  vi.stubGlobal('IS_REACT_ACT_ENVIRONMENT', true)
  vi.stubGlobal('window', { HTMLIFrameElement: class {} })
  vi.stubGlobal('document', page)
  const root = createRoot(element('DIV') as Element), asked: RoomAction[] = []
  const show = (notices: Notice[], canUndo = true) => {
    made.length = 0
    act(() => root.render(<Notices notices={notices} canUndo={canUndo} act={action => asked.push(action)} />))
  }
  show(notices)
  close = () => act(() => root.unmount())
  /** The button as it is now. */
  const button = (name: string) => made.filter(({ type, props }) => type === 'button' && props.children === name).at(-1)!.props
  return {
    show,
    /** What a press on it asks for. */
    press(name: string) {
      act(() => button(name).onClick())
      return asked.splice(0)
    },
    isOff: (name: string) => !!button(name)['aria-disabled'],
  }
}

it('undoes once, because a second press before the new state would undo something else', () => {
  const { press, isOff, show } = open([added('n1')])
  expect(isOff('Desfazer')).toBe(false)
  expect(press('Desfazer')).toEqual([{ type: 'undo' }])
  expect(isOff('Desfazer')).toBe(true)
  expect(press('Desfazer')).toEqual([])
  // Something else changes before the engine answers.
  show([added('n1'), added('n2', ['dismiss'])])
  expect(press('Desfazer')).toEqual([])
  // The next mashup has its own undo.
  show([added('n3')])
  expect(isOff('Desfazer')).toBe(false)
  expect(press('Desfazer')).toEqual([{ type: 'undo' }])
})

it('can undo again after the engine refused it', () => {
  const { press, show } = open([added('n1')])
  press('Desfazer')
  // While it cannot undo, the button is not there.
  show([added('n1')], false)
  show([added('n1')])
  expect(press('Desfazer')).toEqual([{ type: 'undo' }])
})
