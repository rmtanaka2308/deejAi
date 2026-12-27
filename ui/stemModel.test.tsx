import { renderToStaticMarkup } from 'react-dom/server'
import { expect, it, vi } from 'vitest'
import { StemModelQuestion } from './components/StemModelQuestion'
import type { Request, Response, StemModel } from './contract.generated'
import { prepareStemModel } from './stemModel'

// Acceptance tests for the notice of the first separation (#483, RNF-12), with the words and the order of docs/design/mashup.html.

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
vi.mock('./components/AlertDialog', () => ({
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
  return node?.props ? words(node.props.children) : ''
}

const missing: StemModel = { state: 'missing', accepted: false, downloadBytes: 84141911 }

function render(open = true) {
  made.length = 0
  const answers: boolean[] = []
  const html = renderToStaticMarkup(
    <StemModelQuestion open={open} downloadBytes={missing.downloadBytes} answer={accepted => answers.push(accepted)} />)
  const button = (name: string) => made.find(({ type, props }) => type === 'button' && words(props.children) === name)!.props
  const close = () => made.find(({ props }) => 'onOpenChange' in props)!.props.onOpenChange(false)
  return { html, text: html.replace(/<[^>]+>/g, '|').replace(/\|+/g, '|'), answers, button, close }
}

it('asks with the approved words, and only when it is open', () => {
  expect(render().text).toBe('|Separar as músicas?|O modelo que separa voz e instrumentos é só para uso pessoal e de '
    + 'pesquisa.|O download é feito uma vez. Suas músicas ficam neste computador.|Recusar|Aceitar e baixar (84 MB)|')
  expect(render(false).html).toBe('')
})

it('only the button that accepts accepts, and Esc refuses', () => {
  const accepting = render()
  accepting.button('Aceitar e baixar (84 MB)').onClick()
  expect(accepting.answers).toEqual([true])

  const refusing = render()
  expect(refusing.button('Recusar')).toHaveProperty('data-closes')
  refusing.close()
  expect(refusing.answers).toEqual([false])
  // The focus starts on it, so an Enter already on its way downloads nothing.
  const focus = made.find(({ props }) => 'initialFocus' in props)!.props.initialFocus
  expect(focus).toBeDefined()
  expect(made.find(({ props }) => words(props.children) === 'Recusar' && props.ref)?.props.ref).toBe(focus)
})

/** An app that answers with this model and starts, or refuses, the download. */
function app(stemModel: StemModel, refusal?: string) {
  const sent: Request[] = []
  const state = { ok: true, revision: 0, canUndo: false, canRedo: false } as const
  const send = async (request: Request): Promise<Response> => {
    sent.push(request)
    if (request.op === 'readStemModel') return { ...state, stemModel }
    if (refusal) return { ...state, ok: false, error: { code: 'JobUnavailable', path: 'job', message: refusal } }
    return { ...state, jobId: 'j1' }
  }
  return { sent, send }
}

it('downloads only after a yes, and a no leaves everything as it was', async () => {
  const no = app(missing), yes = app(missing)
  expect(await prepareStemModel(no.send, async () => false)).toEqual({ state: 'refused', message: 'Nada foi baixado.' })
  expect(no.sent).toEqual([{ op: 'readStemModel' }])

  const ask = vi.fn(async () => true)
  expect(await prepareStemModel(yes.send, ask)).toEqual({ state: 'downloading', jobId: 'j1' })
  expect(ask).toHaveBeenCalledWith(missing)
  expect(yes.sent[1]).toEqual({ op: 'startJob', job: { kind: 'download_stem_model', accepted: true } })
})

it('does not ask who already accepted, follows a download in progress and shows why it was refused', async () => {
  const never = vi.fn(async () => false)
  expect(await prepareStemModel(app({ ...missing, state: 'ready', accepted: true }).send, never)).toEqual({ state: 'ready' })
  expect(await prepareStemModel(app({ ...missing, state: 'downloading', accepted: true, jobId: 'j7' }).send, never))
    .toEqual({ state: 'downloading', jobId: 'j7' })
  const again = app({ ...missing, accepted: true })
  expect(await prepareStemModel(again.send, never)).toEqual({ state: 'downloading', jobId: 'j1' })
  expect(again.sent[1]).toEqual({ op: 'startJob', job: { kind: 'download_stem_model' } })
  expect(await prepareStemModel(app({ ...missing, accepted: true }, 'Sem Node.').send, never))
    .toEqual({ state: 'failed', message: 'Sem Node.' })
  expect(never).not.toHaveBeenCalled()
})
