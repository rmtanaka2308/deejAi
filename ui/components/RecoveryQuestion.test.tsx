import { renderToStaticMarkup } from 'react-dom/server'
import { expect, it, vi } from 'vitest'
import type { RoomAction, RoomState } from '../room/state'
import { RecoveryQuestion } from './RecoveryQuestion'
import { VersionQuestion } from './VersionQuestion'

// Acceptance tests for issue #236 (RNF-07): recovery dialog texts, buttons, focus/Esc on "Agora não",
// and one dialog at a time ("Salvar a mixagem?" > recovery > version).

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

vi.mock('./AlertDialog', () => ({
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

const clean = (html: string) => html.replace(/<[^>]+>/g, ' ').replace(/\s+/g, ' ').replace(/ ([.,:])/g, '$1').trim()

function renderRecovery(project: RoomState['project']) {
  made.length = 0
  const actions: RoomAction[] = []
  const html = renderToStaticMarkup(<RecoveryQuestion project={project} act={action => actions.push(action)} />)
  const buttons = made.filter(({ type }) => type === 'button').map(({ props }) => ({ props, name: words(props.children).trim() }))
  const contentProps = made.find(({ props }) => 'initialFocus' in props)?.props
  const close = () => made.find(({ props }) => 'onOpenChange' in props)?.props.onOpenChange(false)
  return {
    html,
    title: clean(/<h2>([^]*?)<\/h2>/.exec(html)?.[1] ?? ''),
    description: clean(/<section>([^]*?)<\/section>/.exec(html)?.[1] ?? ''),
    names: buttons.map(({ name }) => name),
    buttons,
    initialFocus: contentProps?.initialFocus,
    click(name: string) {
      actions.length = 0
      const found = buttons.filter(b => b.name === name)
      expect(found, 'button named ' + name).toHaveLength(1)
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

function localTime(daysAgo: number, hour: number, minute: number) {
  const now = new Date()
  return new Date(now.getFullYear(), now.getMonth(), now.getDate() - daysAgo, hour, minute).toISOString()
}

it('shows the approved Portuguese texts and buttons for plural and singular song counts', () => {
  const plural = renderRecovery({
    unsaved: false,
    offer: { id: 'r1', kind: 'recovery', songCount: 8, copiedAt: localTime(0, 21, 40) },
  })
  expect(plural.title).toBe('Recuperar a última mixagem?')
  expect(plural.description).toBe(
    'O deejAi fechou antes de você salvar. Guardamos uma mixagem com 8 músicas, de hoje às 21:40. ' +
    'As últimas mudanças podem não estar nela. Se apagar, não dá para recuperar depois.',
  )
  expect(plural.names).toEqual(['Recuperar', 'Apagar', 'Agora não'])

  const singular = renderRecovery({
    unsaved: false,
    offer: { id: 'r2', kind: 'recovery', songCount: 1, copiedAt: localTime(1, 19, 5) },
  })
  expect(singular.title).toBe('Recuperar a última mixagem?')
  expect(singular.description).toContain('uma mixagem com 1 música, de ontem às 19:05.')
})

it('sends the offer id for each button, maps Esc to Agora não, and sets initial focus on Agora não', () => {
  const dialog = renderRecovery({
    unsaved: false,
    offer: { id: 'r42', kind: 'recovery', songCount: 3, copiedAt: localTime(0, 14, 15) },
  })
  expect(dialog.names).toEqual(['Recuperar', 'Apagar', 'Agora não'])
  expect(dialog.click('Recuperar')).toEqual([{ type: 'answerProjectOffer', id: 'r42', answer: 'recover' }])
  expect(dialog.click('Apagar')).toEqual([{ type: 'answerProjectOffer', id: 'r42', answer: 'delete' }])
  expect(dialog.click('Agora não')).toEqual([{ type: 'answerProjectOffer', id: 'r42', answer: 'later' }])
  expect(dialog.escape()).toEqual([{ type: 'answerProjectOffer', id: 'r42', answer: 'later' }])

  // AlertDialogCancel ("Agora não") receives the same ref passed to AlertDialogContent initialFocus.
  const laterButton = dialog.buttons.find(b => b.name === 'Agora não')
  expect(dialog.initialFocus).toBeDefined()
  expect(laterButton?.props['data-closes']).toBe(true)
})

it('shows only one dialog at a time: SaveQuestion takes precedence over recovery, and recovery does not open VersionQuestion', () => {
  const recoveryOffer: RoomState['project'] = {
    unsaved: true,
    asking: true,
    offer: { id: 'r1', kind: 'recovery', songCount: 4, copiedAt: localTime(0, 20, 0) },
  }
  expect(renderRecovery(recoveryOffer).title).toBe('')

  const versionOffer: RoomState['project'] = {
    unsaved: false,
    offer: {
      id: 'v1', kind: 'version', name: 'Fim de tarde',
      copiedAt: localTime(0, 21, 40), savedAt: localTime(1, 19, 5),
    },
  }
  expect(renderRecovery(versionOffer).title).toBe('')

  // When a recovery offer is active (and not asking), RecoveryQuestion renders and VersionQuestion does not.
  const activeRecovery: RoomState['project'] = {
    unsaved: false,
    offer: { id: 'r3', kind: 'recovery', songCount: 2, copiedAt: localTime(0, 18, 30) },
  }
  expect(renderRecovery(activeRecovery).title).toBe('Recuperar a última mixagem?')
  const versionHtml = renderToStaticMarkup(<VersionQuestion project={activeRecovery} act={() => {}} />)
  expect(versionHtml).toBe('')
})
