import { ArrowLeft, CircleCheck, Download, KeyRound, LoaderCircle, LockKeyhole, RotateCw, TriangleAlert, X, type LucideIcon } from 'lucide-react'
import { useCallback, useEffect, useLayoutEffect, useRef, useState, useSyncExternalStore } from 'react'
import { isKnown, missedText, solutionText, stateText, stepOf, type SetupStep } from '../chat/setup'
import type { ChatAct, ChatState } from '../chat/state'
import { agentNames } from '../chat/texts'
import type { ChatAgent, ChatAgentKind } from '../contract.generated'
import { clearCoverMisses } from '../room/covers'
import {
  connectSpotify, disconnectSpotify, getSpotifyClientId, isSpotifyConnected, SPOTIFY_REDIRECT_URI, spotifySnapshot,
  subscribeSpotify,
} from '../room/spotify'
import { Button } from './Button'
import { Dialog, DialogContent, DialogTitle } from './Dialog'
import { IconButton } from './IconButton'
import { body, Choice, Guide, Mark } from './SetupGuide'
import './theme.css'

type View = { settings: boolean, guide?: { agent?: ChatAgentKind, from: 'settings' | 'choice' | 'chat' } }
const closed: View = { settings: false }
export type Setup = ReturnType<typeof useSetup>

/**
 * What the window shows, and when it opens by itself: only after the person asks for something that needs an AI.
 * `onTalk` opens the chat.
 */
export function useSetup(chat: ChatState | undefined, act: ChatAct, onTalk: () => void) {
  const [view, setView] = useState(closed)
  const fromRoom = useRef<HTMLButtonElement>(null)
  /** The person asked for something, and the app does not know yet whether the AI is ready. */
  const [waiting, setWaiting] = useState(false)
  const [missed, setMissed] = useState(false)
  const agents = chat && !chat.failed ? chat.agents : []
  // A check starts by forgetting what was known, and the step stays on the screen meanwhile.
  const [known, setKnown] = useState<ChatAgent[]>([])
  const latest = agents.map(now => isKnown(now) ? now : known.find(({ agent }) => agent === now.agent) ?? now)
  if (latest.length !== known.length || latest.some((one, i) => one !== known[i])) setKnown(latest)
  const checking = agents.some(status => !isKnown(status))

  const usable = latest.filter(status => stepOf(status) !== 'locked').map(({ agent }) => agent)
  // An agent that the app does not release any more cannot be the one, even when it was chosen.
  const target = chat?.agent && usable.includes(chat.agent) ? chat.agent : usable.length === 1 ? usable[0] : undefined
  const chosen = agents.find(({ agent }) => agent === chat?.agent)
  const unsure = chosen ? !isKnown(chosen) : checking
  const openGuide = useCallback((agent?: ChatAgentKind) => {
    setWaiting(false)
    setMissed(false)
    setView({ settings: false, guide: { agent, from: 'chat' } })
  }, [])
  if (waiting && !unsure) {
    if (chosen?.ready) setWaiting(false)
    else openGuide(target)
  }

  const agent = view.guide?.agent, step = agent && stepOf(latest.find(status => status.agent === agent))
  /** The check that the person asked for, and the step where it started. */
  const manual = useRef<SetupStep>(undefined), asking = useRef(false), now = useRef({ checking, step })
  now.current = { checking, step }
  const conclude = useCallback(() => {
    if (manual.current && manual.current === now.current.step) setMissed(true)
    manual.current = undefined
  }, [])
  useEffect(() => { if (!checking) conclude() }, [checking, conclude])
  useEffect(() => setMissed(false), [step])
  const check = useCallback(async (byHand: boolean) => {
    if (asking.current || now.current.checking) return
    asking.current = true
    if (byHand) {
      setMissed(false)
      manual.current = now.current.step
    }
    await act({ kind: 'checkAgents' })
    asking.current = false
    // The answer may have come before the page saw that the check had started.
    setTimeout(() => { if (!now.current.checking) conclude() })
  }, [act, conclude])

  const guiding = !!step && step !== 'ready'
  useEffect(() => {
    if (!guiding) return
    const back = () => void check(false)
    addEventListener('focus', back)
    return () => removeEventListener('focus', back)
  }, [guiding, check])

  return {
    view, latest, usable, agent, step, checking, missed, waiting, unsure, check,
    system: chat?.system ?? 'windows' as const,
    /** Without an AI, there is nothing here. */
    problem: !chat ? 'O assistente IA não está disponível agora.' : chat.failed,
    openSettings: useCallback(() => setView({ settings: true }), []),
    solve: (agent: ChatAgentKind) => { setMissed(false); setView({ settings: true, guide: { agent, from: 'settings' } }) },
    pick: (agent: ChatAgentKind) => { setMissed(false); setView({ settings: false, guide: { agent, from: 'choice' } }) },
    fromRoom,
    /** Before anything that needs an AI. Who only wants to connect already sees the window. */
    connect: (button?: HTMLButtonElement) => {
      fromRoom.current = button ?? null
      if (unsure) setWaiting(true)
      else openGuide(target)
    },
    openGuide,
    giveUp: () => setWaiting(false),
    close: () => setView(closed),
    back: () => setView(({ settings, guide }) => guide?.from === 'settings' ? { settings }
      : guide?.from === 'choice' ? { settings, guide: { from: 'chat' } } : closed),
    talk() {
      fromRoom.current = null
      if (agent && agent !== chat?.agent) void act({ kind: 'chooseAgent', agent })
      onTalk()
      setView(closed)
    },
  }
}

const looks: Record<SetupStep, [LucideIcon, string]> = {
  ready: [CircleCheck, 'text-success'], missing: [Download, 'text-muted-foreground'], login: [KeyRound, 'text-warning'],
  checking: [LoaderCircle, 'text-muted-foreground [&_svg]:[animation:turn_var(--motion-turn)]'], outdated: [TriangleAlert, 'text-destructive'],
  error: [TriangleAlert, 'text-destructive'], locked: [LockKeyhole, 'text-muted-foreground'],
}

function SpotifySettings({ say }: { say: (words: string) => void }) {
  useSyncExternalStore(subscribeSpotify, spotifySnapshot, spotifySnapshot)
  const connected = isSpotifyConnected()
  const [clientId, setClientId] = useState(getSpotifyClientId)
  const [busy, setBusy] = useState(false)
  const [error, setError] = useState<string>()
  const abortRef = useRef<AbortController | null>(null)
  useEffect(() => () => abortRef.current?.abort(), [])

  async function onConnect() {
    abortRef.current?.abort()
    const controller = new AbortController()
    abortRef.current = controller
    setBusy(true)
    setError(undefined)
    const res = await connectSpotify(clientId, controller.signal)
    setBusy(false)
    if (res.ok) {
      clearCoverMisses()
      say('Spotify conectado para capas.')
    } else {
      setError(res.error)
      say(res.error)
    }
  }

  return <section aria-label="Capas pelo Spotify (opcional)" className="flex flex-col gap-2">
    <div className="flex items-center justify-between">
      <h3 className="font-semibold">Capas pelo Spotify (opcional)</h3>
      <span className={'flex items-center gap-1 text-sm [&_svg]:size-4 ' + (connected ? 'text-success' : 'text-muted-foreground')}>
        {connected ? <><CircleCheck />Conectado</> : 'Desconectado'}
      </span>
    </div>
    <details open={connected || !!error || undefined} className="rounded-lg border border-border bg-background p-3 text-sm">
      <summary className="cursor-pointer text-muted-foreground hover:text-foreground">
        {connected ? 'Gerenciar conexão com o Spotify' : 'Configurar busca extra de capas pelo Spotify'}
      </summary>
      <div className="mt-2 flex flex-col gap-2">
        <p className="text-muted-foreground">
          Opcional: usado só quando o arquivo não traz capa própria nem encontramos capa pública. Crie um app em{' '}
          <a href="https://developer.spotify.com/dashboard" target="_blank" rel="noreferrer" className="underline">
            Spotify Dashboard
          </a>{' '}
          com Redirect URI <code className="select-all">{SPOTIFY_REDIRECT_URI}</code> e cole o Client ID abaixo.
        </p>
        <div className="flex items-center gap-2">
          <input
            type="text"
            value={clientId}
            onChange={e => setClientId(e.target.value)}
            placeholder="Client ID do Spotify"
            aria-label="Client ID do Spotify"
            disabled={busy}
            className="min-w-0 flex-1 rounded border border-border bg-background px-2 py-1 text-sm"
          />
          {connected ? <Button variant="outline" onClick={() => { disconnectSpotify(); say('Spotify desconectado.') }}>
            Desconectar
          </Button> : <Button variant="outline" disabled={busy || !clientId.trim()} onClick={() => void onConnect()}>
            {busy ? 'Aguardando login…' : 'Conectar Spotify'}
          </Button>}
        </div>
        {error && <p className="text-destructive">{error}</p>}
      </div>
    </details>
  </section>
}

function Settings({ setup: { latest, checking, problem, check, solve }, agents, say }: { setup: Setup, agents: ChatAgent[], say: (words: string) => void }) {
  const was = useRef(checking)
  useEffect(() => {
    if (was.current && !checking) say('Verificação concluída.')
    was.current = checking
  }, [checking, say])
  if (problem) return <div className={body}><p>{problem}</p><SpotifySettings say={say} /></div>
  // The one that is locked stays so, whatever the check says.
  const rows = agents.map((status, i) => stepOf(latest[i]) === 'locked' ? latest[i] : status)
  const first = rows.find(status => solutionText(status))?.agent
  return <div className={body}><section aria-label="Assistente IA" className="flex flex-col gap-2">
    <div className="flex items-center justify-between"><h3 className="font-semibold">Assistente IA</h3>
      <span className={'inline-flex ' + (checking ? '[&_svg]:[animation:turn_var(--motion-turn)]' : '')}>
        <IconButton icon={RotateCw} name="Verificar de novo" data-first={!first || undefined} aria-busy={checking} onClick={() => {
          if (!checking) say('Verificando…')
          void check(true)
        }} /></span></div>
    <ul className="flex list-none flex-col rounded-lg border border-border bg-background">{rows.map(status => {
      const { agent } = status, step = stepOf(status), name = agentNames[agent]
      const [Icon, look] = looks[agent === 'openrouter' && (step === 'missing' || step === 'outdated') ? 'error' : step]
      const action = solutionText(status)
      return <li key={agent} className="flex items-center gap-3 border-border px-3 py-3 not-first:border-t">
        <Mark agent={agent} />
        <span className="min-w-0 flex-1"><strong className="block font-semibold">{name}</strong>
          <span className={'flex items-center gap-1 text-sm [&_svg]:size-4 [&_svg]:shrink-0 ' + look}><Icon />{stateText(status)}</span></span>
        {action && <Button variant="outline" data-agent={agent} data-first={agent === first || undefined} aria-label={`${action} ${name}`}
          onClick={() => solve(agent)}>{action}</Button>}
      </li>
    })}</ul>
  </section>
  <SpotifySettings say={say} /></div>
}

/** The settings and the guide are the same window. `returnTo` gives what gets the focus when it closes. */
export function SetupWindow({ setup, agents, returnTo }: { setup: Setup, agents: ChatAgent[], returnTo: () => HTMLElement | null }) {
  const { view: { settings, guide }, latest, agent, step, checking, missed, back, close } = setup
  const isOpen = settings || !!guide
  const popup = useRef<HTMLDivElement>(null)
  const [spoken, setSpoken] = useState('')
  // Readers skip a text equal to the last one, so a repeated one gains an invisible difference.
  const say = useCallback((text: string) => setSpoken(last => last === text ? text + '\u00a0' : text), [])
  const screen = !isOpen ? undefined : !guide ? 'settings' : agent ? `${agent} ${step}` : 'choice'
  const last = useRef<{ screen?: string, agent?: ChatAgentKind }>({})
  const first = () => popup.current?.querySelector<HTMLElement>(!guide && last.current.agent ? `[data-agent="${last.current.agent}"]` : '[data-first]')
    ?? popup.current?.querySelector<HTMLElement>('[data-first], [data-close]')
  useLayoutEffect(() => {
    const before = last.current
    // When the window opens, it gives the focus by itself.
    if (screen && before.screen) first()?.focus()
    if (screen && before.screen && agent && agent === before.agent)
      say(step === 'ready' ? agentNames[agent] + ' pronto.' : step === 'login' ? (agent === 'openrouter' ? 'Configure OPENROUTER_API_KEY.' : 'Instalado. Agora entre na conta.') : '')
    if (!screen) setSpoken('')
    last.current = { screen, agent }
  }, [screen])
  useEffect(() => {
    if (!missed || !agent || !step) return
    popup.current?.querySelector<HTMLElement>('[data-retry]')?.focus()
    say(missedText(agent, step))
  }, [missed])

  const name = agent && agentNames[agent]
  const title = !guide ? 'Configurações' : !name ? 'Qual IA você quer usar?'
    : agent === 'openrouter' ? (step === 'login' || step === 'missing' || step === 'outdated' ? 'Configurar ' + name : name)
    : step === 'missing' ? 'Instalar o ' + name : step === 'login' ? 'Entrar no ' + name : step === 'outdated' ? 'Atualizar o ' + name : name
  return <Dialog open={isOpen} disablePointerDismissal onOpenChange={(open, { reason }) => {
    if (!open) (reason === 'escape-key' ? back : close)()
  }}>
    <DialogContent ref={popup} initialFocus={() => first() ?? true} finalFocus={() => {
      const button = setup.fromRoom.current
      setup.fromRoom.current = null
      return button?.isConnected ? button : returnTo() ?? true
    }} onKeyDownCapture={event => {
      // As in the model list, Escape goes back one level even if a button's tooltip is open.
      if (event.key !== 'Escape' || event.nativeEvent.isComposing) return
      event.preventDefault()
      event.stopPropagation()
      back()
    }}>
      {isOpen && <><div className="flex items-center gap-2 border-b border-border py-3 pr-3 pl-6 narrow:pl-4">
        {guide && guide.from !== 'chat' && <IconButton icon={ArrowLeft} name="Voltar" onClick={back} />}
        <DialogTitle>{agent && <Mark agent={agent} />}<span className="min-w-0">{title}</span></DialogTitle>
        <IconButton icon={X} name="Fechar" data-close onClick={close} />
      </div>
      {!guide ? <Settings setup={setup} agents={agents} say={say} />
        : !agent || !step ? <Choice agents={setup.usable} onPick={setup.pick} />
        : <Guide key={agent + step} agent={agent} step={step} status={latest.find(status => status.agent === agent)} system={setup.system} checking={checking}
          missed={missed} say={say} onTalk={setup.talk} onCheck={() => {
            if (!checking) say('Verificando…')
            void setup.check(true)
          }} />}</>}
      <p role="status" className="sr-only">{spoken}</p>
    </DialogContent>
  </Dialog>
}
