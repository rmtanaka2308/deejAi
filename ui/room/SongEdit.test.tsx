import { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, describe, expect, it, vi } from 'vitest'
import { Player } from './Player'
import { scenes } from './scenes'
import type { Playback, RoomAction, RoomState } from './state'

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

type FakeNode = {
  nodeType: number
  tagName: string
  parentNode: FakeNode | null
  childNodes: FakeNode[]
  attributes: Map<string, string>
  disabled?: boolean
  style: Record<string, string>
  ownerDocument: FakeDocument
  isConnected: boolean
  addEventListener(): void
  removeEventListener(): void
  appendChild(child: FakeNode): FakeNode
  insertBefore(child: FakeNode, before: FakeNode | null): FakeNode
  removeChild(child: FakeNode): FakeNode
  setAttribute(name: string, value: string): void
  removeAttribute(name: string): void
  getAttribute(name: string): string | null
  contains(target: FakeNode | null): boolean
  querySelectorAll(selector: string): FakeNode[]
  focus: ReturnType<typeof vi.fn>
}

type FakeDocument = {
  nodeType: number
  activeElement: FakeNode | null
  body: FakeNode
  addEventListener(): void
  removeEventListener(): void
  createElement(tagName: string): FakeNode
  createElementNS(_ns: string, tagName: string): FakeNode
  createTextNode(nodeValue: string): { nodeType: number, nodeValue: string, parentNode: FakeNode | null }
}

function createFakeDom() {
  const listeners = new Map<string, Set<(event: any) => void>>()
  const setConnected = (node: any, value: boolean) => {
    if (!node || typeof node !== 'object') return
    node.isConnected = value
    if (Array.isArray(node.childNodes)) {
      for (const child of node.childNodes) setConnected(child, value)
    }
  }
  const makeElement = (tagName: string, doc: FakeDocument, connected = false): FakeNode => {
    const node: FakeNode = {
      nodeType: 1,
      tagName: tagName.toUpperCase(),
      parentNode: null,
      childNodes: [],
      attributes: new Map(),
      style: {},
      ownerDocument: doc,
      isConnected: connected,
      addEventListener() {},
      removeEventListener() {},
      appendChild(child) {
        if (child.parentNode) child.parentNode.removeChild(child)
        child.parentNode = node
        node.childNodes.push(child)
        setConnected(child, node.isConnected)
        return child
      },
      insertBefore(child, before) {
        if (child.parentNode) child.parentNode.removeChild(child)
        child.parentNode = node
        const index = before ? node.childNodes.indexOf(before) : -1
        if (index >= 0) node.childNodes.splice(index, 0, child)
        else node.childNodes.push(child)
        setConnected(child, node.isConnected)
        return child
      },
      removeChild(child) {
        const index = node.childNodes.indexOf(child)
        if (index >= 0) node.childNodes.splice(index, 1)
        child.parentNode = null
        setConnected(child, false)
        return child
      },
      setAttribute(name, value) {
        node.attributes.set(name, String(value))
        if (name === 'disabled') node.disabled = true
      },
      removeAttribute(name) {
        node.attributes.delete(name)
        if (name === 'disabled') node.disabled = false
      },
      getAttribute(name) {
        return node.attributes.get(name) ?? null
      },
      contains(target) {
        let cur: FakeNode | null = target
        while (cur) {
          if (cur === node) return true
          cur = cur.parentNode
        }
        return false
      },
      querySelectorAll() {
        const found: FakeNode[] = []
        const walk = (cur: FakeNode) => {
          for (const child of cur.childNodes) {
            if (child.nodeType !== 1) continue
            const isInputOrButton = (child.tagName === 'INPUT' || child.tagName === 'BUTTON') && !child.disabled
            if (isInputOrButton) found.push(child)
            walk(child)
          }
        }
        walk(node)
        return found
      },
      focus: vi.fn(),
    }
    node.focus.mockImplementation(() => {
      doc.activeElement = node
    })
    return node
  }

  const doc: FakeDocument = {
    nodeType: 9,
    activeElement: null,
    body: null as unknown as FakeNode,
    addEventListener() {},
    removeEventListener() {},
    createElement(tagName) {
      return makeElement(tagName, doc, false)
    },
    createElementNS(_ns, tagName) {
      return makeElement(tagName, doc, false)
    },
    createTextNode(nodeValue) {
      return { nodeType: 3, nodeValue, parentNode: null }
    },
  }
  doc.body = makeElement('BODY', doc, true)
  const container = makeElement('DIV', doc, true)
  doc.body.appendChild(container)

  const win = {
    HTMLIFrameElement: class {},
    addEventListener(type: string, fn: (event: any) => void) {
      let set = listeners.get(type)
      if (!set) {
        set = new Set()
        listeners.set(type, set)
      }
      set.add(fn)
    },
    removeEventListener(type: string, fn: (event: any) => void) {
      listeners.get(type)?.delete(fn)
    },
    dispatchEvent(type: string, event: any) {
      for (const fn of listeners.get(type) ?? []) fn(event)
    },
  }

  return { doc, container, win }
}

function words(node: any): string {
  if (Array.isArray(node)) return node.map(words).join('')
  if (typeof node === 'string' || typeof node === 'number') return String(node)
  return node?.props && !node.props['aria-hidden'] ? words(node.props.children) : ''
}

let unmount = () => {}

afterEach(() => {
  unmount()
  unmount = () => {}
  vi.unstubAllGlobals()
})

function mountPlayer(initialState: RoomState) {
  vi.stubGlobal('IS_REACT_ACT_ENVIRONMENT', true)
  const dom = createFakeDom()
  vi.stubGlobal('document', dom.doc)
  vi.stubGlobal('window', dom.win)
  const root = createRoot(dom.container as unknown as Element)
  const actions: RoomAction[] = []
  const change = vi.fn()
  const render = (state: RoomState) => {
    made.length = 0
    act(() => {
      root.render(
        <Player
          playback={state.playback}
          queue={state.queue}
          blocked={state.blocked}
          output={state.output}
          shuffle={state.shuffle}
          coming={false}
          change={change}
          act={action => actions.push(action)}
        />,
      )
    })
  }
  render(initialState)
  unmount = () => act(() => root.unmount())

  const findButton = (name: string) =>
    made.find(({ type, props }) => type === 'button' && (props['aria-label'] ?? words(props.children)).trim() === name)
  const findDialog = () => made.find(({ props }) => props.role === 'dialog')
  const findBackdrop = () => made.find(({ props }) => props.className === 'song-edit-backdrop')
  const findForm = () => made.find(({ type }) => type === 'form')
  const findInputs = () => made.filter(({ type, props }) => type === 'input' && props.type === 'text')

  const captureRender = (fn: () => void) => {
    const before = made.length
    act(fn)
    if (made.length > before) made.splice(0, before)
  }

  return {
    dom,
    actions,
    render,
    findButton,
    findDialog,
    findBackdrop,
    findForm,
    findInputs,
    clickButton(name: string) {
      const btn = findButton(name)
      expect(btn, `button "${name}"`).toBeDefined()
      captureRender(() => { btn!.props.onClick?.({}) })
    },
    setInput(index: number, value: string) {
      const input = findInputs()[index]
      expect(input, `input #${index}`).toBeDefined()
      captureRender(() => { input!.props.onChange?.({ target: { value } }) })
    },
    submit() {
      const form = findForm()
      expect(form, 'form').toBeDefined()
      const event = { preventDefault: vi.fn() }
      captureRender(() => { form!.props.onSubmit?.(event) })
      return event
    },
    keyDownDialog(key: string, extra: Record<string, any> = {}) {
      const dialog = findDialog()
      expect(dialog, 'dialog').toBeDefined()
      const event = { key, shiftKey: false, repeat: false, preventDefault: vi.fn(), stopPropagation: vi.fn(), ...extra }
      captureRender(() => { dialog!.props.onKeyDown?.(event) })
      return event
    },
  }
}

const withPlayback = (playback?: Playback): RoomState => ({ ...scenes.playing.state, playback })

describe('SongEdit in Player', () => {
  it('opens dialog prefilled with current song title and artist, shows note/hint, and saves changes', () => {
    const view = mountPlayer(scenes.playing.state)

    const trigger = view.findButton('Editar nome e autor')
    expect(trigger).toBeDefined()
    expect(trigger!.props['data-tip']).toBe('Editar nome e autor')
    expect(trigger!.props['aria-haspopup']).toBe('dialog')
    expect(trigger!.props['aria-expanded']).toBe(false)
    expect(view.findDialog()).toBeUndefined()

    view.clickButton('Editar nome e autor')

    const dialog = view.findDialog()
    expect(dialog).toBeDefined()
    expect(dialog!.props['aria-modal']).toBe('true')
    const [titleInput, artistInput] = view.findInputs()
    expect(titleInput.props.value).toBe('Maré')
    expect(artistInput.props.value).toBe('Nina Sul')
    // Save starts disabled until something changes.
    expect(view.findButton('Salvar')!.props.disabled).toBe(true)
    // Required hint and note texts are rendered.
    const allText = made.map(({ props }) => words(props.children)).join(' ')
    expect(allText).toContain('Vazio usa o nome do arquivo')
    expect(allText).toContain('Muda só no deejAi; não altera o arquivo de áudio.')

    // Focus moved to the first input on open.
    expect(view.dom.doc.activeElement?.tagName).toBe('INPUT')

    // Edit title and artist, then submit.
    view.setInput(0, 'Maré (Versão Acústica)')
    view.setInput(1, 'Nina Sul e Banda')
    expect(view.findButton('Salvar')!.props.disabled).toBe(false)
    view.submit()

    expect(view.actions).toEqual([
      { type: 'editSongInfo', songId: 'mare', title: 'Maré (Versão Acústica)', artist: 'Nina Sul e Banda' },
    ])
    // Dialog closed and focus returned to the trigger button.
    expect(view.findDialog()).toBeUndefined()
    expect(view.dom.doc.activeElement?.getAttribute('aria-label')).toBe('Editar nome e autor')
  })

  it('allows saving empty title (falls back to file name) and empty artist', () => {
    const view = mountPlayer(scenes.playing.state)
    view.clickButton('Editar nome e autor')
    view.setInput(0, '')
    view.setInput(1, '')
    expect(view.findButton('Salvar')!.props.disabled).toBe(false)
    view.submit()

    expect(view.actions).toEqual([
      { type: 'editSongInfo', songId: 'mare', title: '', artist: '' },
    ])
    expect(view.findDialog()).toBeUndefined()
  })

  it('cancels without sending on Cancelar, Escape, and clicking outside on backdrop', () => {
    const view = mountPlayer(scenes.playing.state)

    // Cancelar button
    view.clickButton('Editar nome e autor')
    view.setInput(0, 'Mudado')
    view.clickButton('Cancelar')
    expect(view.actions).toEqual([])
    expect(view.findDialog()).toBeUndefined()
    expect(view.dom.doc.activeElement?.getAttribute('aria-label')).toBe('Editar nome e autor')

    // Escape key inside dialog
    view.clickButton('Editar nome e autor')
    view.setInput(0, 'Outro')
    const esc = view.keyDownDialog('Escape')
    expect(esc.preventDefault).toHaveBeenCalled()
    expect(esc.stopPropagation).toHaveBeenCalled()
    expect(view.actions).toEqual([])
    expect(view.findDialog()).toBeUndefined()
    expect(view.dom.doc.activeElement?.getAttribute('aria-label')).toBe('Editar nome e autor')

    // Backdrop click cancels; clicking inside dialog content does not close.
    view.clickButton('Editar nome e autor')
    const backdrop = view.findBackdrop()!
    const innerEvent = { target: {}, currentTarget: { self: true }, preventDefault: vi.fn() }
    act(() => { backdrop.props.onMouseDown(innerEvent) })
    expect(view.findDialog()).toBeDefined()

    const outsideTarget = {}
    const outsideEvent = { target: outsideTarget, currentTarget: outsideTarget, preventDefault: vi.fn() }
    made.length = 0
    act(() => { backdrop.props.onMouseDown(outsideEvent) })
    expect(outsideEvent.preventDefault).toHaveBeenCalled()
    expect(view.actions).toEqual([])
    expect(view.findDialog()).toBeUndefined()
  })

  it('keeps Space/Enter inside the dialog and traps Tab cycling between fields and buttons', () => {
    const view = mountPlayer(scenes.playing.state)
    view.clickButton('Editar nome e autor')

    const space = view.keyDownDialog(' ')
    expect(space.stopPropagation).toHaveBeenCalled()
    expect(space.preventDefault).not.toHaveBeenCalled()

    const enter = view.keyDownDialog('Enter')
    expect(enter.stopPropagation).toHaveBeenCalled()

    // While Save is disabled, focusable elements are [titleInput, artistInput, Cancelar].
    const titleNode = view.dom.doc.activeElement!
    expect(titleNode.tagName).toBe('INPUT')

    // Shift+Tab from first element wraps to last enabled focusable (Cancelar).
    const shiftTab = view.keyDownDialog('Tab', { shiftKey: true })
    expect(shiftTab.preventDefault).toHaveBeenCalled()
    expect(view.dom.doc.activeElement?.tagName).toBe('BUTTON')

    // Tab from last enabled focusable wraps back to first input.
    const tab = view.keyDownDialog('Tab')
    expect(tab.preventDefault).toHaveBeenCalled()
    expect(view.dom.doc.activeElement).toBe(titleNode)
  })

  it('hides the button for mashup/bridge and missing playback, edits outgoing song on mix, and disables when song id is empty', () => {
    // Hidden while bridge mashup is playing (standalone and during mix).
    const bridgeOnly = mountPlayer(scenes.bridgePlaying.state)
    expect(bridgeOnly.findButton('Editar nome e autor')).toBeUndefined()

    const bridgeMixing = mountPlayer({
      ...scenes.bridgePlaying.state,
      playback: {
        ...scenes.bridgePlaying.state.playback,
        mix: { to: scenes.playing.state.queue[0], transition: { type: 'crossfade', seconds: 8 }, elapsed: 2, total: 8 },
      },
    })
    expect(bridgeMixing.findButton('Editar nome e autor')).toBeUndefined()

    // Hidden when there is no playback / preparing.
    const preparing = mountPlayer(scenes.preparing.state)
    expect(preparing.findButton('Editar nome e autor')).toBeUndefined()
    const noPlayback = mountPlayer(withPlayback(undefined))
    expect(noPlayback.findButton('Editar nome e autor')).toBeUndefined()

    // During a normal mix transition, edits the outgoing playback.song.
    const mixing = mountPlayer(scenes.mixing.state)
    mixing.clickButton('Editar nome e autor')
    expect(mixing.findInputs()[0].props.value).toBe('Maré')
    mixing.setInput(0, 'Maré Nova')
    mixing.submit()
    expect(mixing.actions).toEqual([{ type: 'editSongInfo', songId: 'mare', title: 'Maré Nova', artist: 'Nina Sul' }])

    // Disabled when song.id is empty.
    const emptyId = mountPlayer(withPlayback({
      ...scenes.playing.state.playback!,
      song: { id: '', name: 'Sem Id', artist: 'Alguém' },
    }))
    const btn = emptyId.findButton('Editar nome e autor')
    expect(btn).toBeDefined()
    expect(btn!.props['aria-disabled']).toBe(true)
    emptyId.clickButton('Editar nome e autor')
    expect(emptyId.findDialog()).toBeUndefined()
  })

  it('reflects the new song when changed while closed, and safely closes if the song changes while open', () => {
    const firstState = scenes.playing.state
    const secondSong = { id: 'brisa', name: 'Brisa', artist: 'Lia Vale', seconds: 232 }
    const secondState = withPlayback({ state: 'playing', song: secondSong, position: 10 })

    const view = mountPlayer(firstState)
    // Song changes while closed -> opening shows new song's values.
    view.render(secondState)
    view.clickButton('Editar nome e autor')
    expect(view.findInputs()[0].props.value).toBe('Brisa')
    expect(view.findInputs()[1].props.value).toBe('Lia Vale')

    // User starts typing, then song changes -> dialog closes safely without submitting.
    view.setInput(0, 'Rascunho')
    view.render(firstState)
    expect(view.findDialog()).toBeUndefined()
    expect(view.actions).toEqual([])
    expect(view.dom.doc.activeElement?.getAttribute('aria-label')).toBe('Editar nome e autor')
  })
})
