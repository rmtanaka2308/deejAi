import { Check, ChevronDown, ChevronUp, CircleX, CodeXml, LoaderCircle, Route, Search, Sparkle, TriangleAlert, type LucideIcon } from 'lucide-react'
import { useCallback, useEffect, useId, useLayoutEffect, useRef, useState, type KeyboardEvent, type RefObject, type SyntheticEvent } from 'react'
import { modelRows, type ModelRow } from '../chat/models'
import { solutionText, stateText, stepOf } from '../chat/setup'
import type { ChatAct, ChatState } from '../chat/state'
import { agentNames, effortNames, modelInUse, modelSpoken, openRouterDefaultModel, problemText, usualModel } from '../chat/texts'
import type { ChatAgentKind, ChatEffort } from '../contract.generated'
import { Button } from './Button'
import { ChatLine, spinning } from './ChatTurn'
import { Popover, PopoverContent } from './Popover'
import { Tooltip } from './Tooltip'
import { useKeptFocus } from './useKeptFocus'
import './theme.css'

/** Drawings of our own choice: the brands of the companies have their own rules. */
const looks: Record<ChatAgentKind, [LucideIcon, string]> = {
  claude: [Sparkle, 'text-agent-claude'],
  codex: [CodeXml, 'text-agent-codex'],
  openrouter: [Route, 'text-agent-openrouter'],
}
function AgentIcon({ agent }: { agent: ChatAgentKind }) {
  const [Icon, look] = looks[agent]
  return <Icon className={'size-4 shrink-0 ' + look} />
}

type Props = { chat: ChatState, act: ChatAct, say: (text: string) => void, openGuide: (agent: ChatAgentKind) => void }

/** Shows the model and the effort of the next request, and opens the list to choose another. `listed` is whose models are in it. */
export function ChatModels({ chat, act, say, listed, setListed, openGuide }: Props & {
  listed?: ChatAgentKind, setListed: (agent?: ChatAgentKind) => void
}) {
  const opener = useRef<HTMLButtonElement>(null), search = useRef<HTMLInputElement>(null)
  // The guide takes the focus while the list is still fading away.
  const toGuide = useRef(false)
  useLayoutEffect(() => { if (listed) toGuide.current = false }, [listed])
  /** What opened the list last. It goes on in sight while the list fades away, and who opens it again meanwhile gets a new one. */
  const [shown, setShown] = useState({ listed, first: listed, times: 0 })
  if (shown.listed !== listed) setShown({ listed, first: listed ?? shown.first, times: shown.times + Number(!!listed) })
  const current = chat.agents.find(({ agent }) => agent === chat.agent), { first, times } = shown
  // It may change without closing, as when a screen reader presses the button, and the popover only cares for the first focus.
  useEffect(() => { if (times > 1) search.current?.focus({ preventScroll: true }) }, [times])
  const agent = current?.agent ?? chat.agents[0]?.agent
  if (!agent) return null
  const { effort, modelProblem } = current ?? {}
  const choose = 'Escolher modelo'
  const isOpenRouter = agent === 'openrouter'
  const fallbackName = isOpenRouter ? openRouterDefaultModel : usualModel
  return <Popover open={!!listed} onOpenChange={(open, { event }) => {
    // The button closes by itself what it opened.
    if (!open && !opener.current!.contains(event.target as Node)) setListed(undefined)
  }}>
    <Tooltip text={isOpenRouter ? 'Modelo gratuito' : 'Modelo e esforço'}>
      <button type="button" ref={opener} data-slot="chat-model" aria-haspopup="dialog" aria-expanded={!!listed} aria-label={current?.ready ? modelSpoken(current) : choose}
        onClick={() => setListed(listed ? undefined : agent)}
        className={'-ml-2 flex min-h-control min-w-0 max-w-full cursor-pointer items-center gap-2 rounded-sm px-2 text-foreground hover:bg-cli-surface '
          + '[transition:background-color_var(--motion-fast)] [&_svg]:size-4 [&_svg]:shrink-0 ' + (listed ? 'bg-cli-surface' : '')}>
        {modelProblem ? <TriangleAlert className="text-warning" /> : <AgentIcon agent={agent} />}
        <span className="truncate">{current?.ready ? modelInUse(current)?.name ?? fallbackName : choose}</span>
        {current?.ready && !isOpenRouter && effort && !modelProblem && <span className="shrink-0 text-cli-muted">{effortNames[effort]}</span>}
        <ChevronDown className="text-cli-muted" />
      </button>
    </Tooltip>
    <PopoverContent anchor={opener} aria-label="Modelo e esforço" initialFocus={search} finalFocus={() => toGuide.current ? false : opener.current}>
      {first && <ModelList key={times} chat={chat} act={act} say={say} first={first} search={search} close={() => setListed(undefined)}
        openGuide={agent => {
          toGuide.current = true
          setListed(undefined)
          openGuide(agent)
        }} />}
    </PopoverContent>
  </Popover>
}

const isAgain = 'Escolher de novo volta ao padrão'
const levels: ChatEffort[] = ['low', 'medium', 'high', 'xhigh', 'max']
const heights = ['h-[0.2lh]', 'h-[0.3lh]', 'h-[0.4lh]', 'h-[0.5lh]', 'h-[0.6lh]']
/** How far a level is from the biggest. */
function Bars({ effort }: { effort: ChatEffort }) {
  return <span aria-hidden="true" className="inline-flex shrink-0 items-end gap-px">{levels.map((level, i) =>
    <span key={level} className={`w-1 rounded-[1px] ${heights[i]} ${i <= levels.indexOf(effort) ? 'bg-primary' : 'bg-border'}`} />)}</span>
}

/** The three parts of the list. The arrows go from one to the other, and Tab goes around them. */
function ModelList({ chat, act, say, first, search, close, openGuide }: Props & {
  first: ChatAgentKind, search: RefObject<HTMLInputElement | null>, close: () => void
}) {
  const { agents, agent: chosen, turns, refusal } = chat
  const [tab, setTab] = useState(first)
  const [query, setQuery] = useState('')
  const [withOld, setWithOld] = useState(false)
  const [at, setAt] = useState(() => Math.max(0, modelRows(chat, first, '', false).rows.findIndex(({ isChosen }) => isChosen)))
  /** The app refused the last choice. */
  const [failed, setFailed] = useState(false)
  /** The model that was just chosen, until the app shows it. Then the focus goes to its efforts. */
  const [wanted, setWanted] = useState<ModelRow>()
  const box = useRef<HTMLDivElement>(null), list = useRef<HTMLDivElement>(null)
  const id = useId()

  const searching = !!query.trim(), seen = agents.find(({ agent }) => agent === tab)!, away = !searching && !seen.ready
  const solution = solutionText(seen)
  const { rows, hasOld } = modelRows(chat, tab, query, withOld)
  const count = rows.length + Number(hasOld), active = Math.min(at, count - 1)
  const current = agents.find(({ agent }) => agent === chosen), isShown = !!wanted && wanted.agent === chosen && wanted.id === current?.model?.id
  // Who is faster than the app chooses the effort of the model that was just chosen, and a new model starts without one.
  const next = wanted && !isShown ? agents.find(({ agent }) => agent === wanted.agent) : undefined
  const aimed = next ? { ...next, model: wanted!.id === undefined ? undefined : { id: wanted!.id, name: wanted!.name }, effort: undefined } : current
  const used = aimed?.ready ? modelInUse(aimed) : undefined
  const aimedOpenRouter = aimed?.agent === 'openrouter'
  // The levels belong to that model, so they leave while another agent is in sight.
  const rawEfforts = searching || tab === aimed?.agent
    ? aimedOpenRouter ? [] : aimed?.models?.find(({ id }) => id === used?.id)?.efforts
    : undefined
  const efforts = rawEfforts
  const isOther = turns.length > 0 && !away && (searching ? !!rows[active] && rows[active].agent !== chosen : tab !== chosen)
  const note = failed && refusal ? refusal
    : isOther ? 'Trocar de agente começa uma conversa nova.'
    : !away && !searching && tab === 'openrouter'
      ? seen.models?.length
        ? 'Só modelos grátis (:free) com ferramentas. Padrão: openrouter/free. Sem esforço.'
        : 'Só modelos grátis (:free) com ferramentas. Padrão: openrouter/free. Os outros modelos aparecem aqui quando o OpenRouter informa a lista.'
    : !away && !searching && !seen.models?.length ? `Os outros modelos aparecem aqui quando o ${agentNames[tab]} informa a lista.`
    : efforts?.length ? 'Mais esforço pensa melhor, demora mais e gasta mais da sua cota.' : undefined

  const part = (selector: string) => box.current?.querySelector<HTMLElement>(selector)
  const toEfforts = () => part('[role="radio"][tabindex="0"]')
  const enter = useCallback(() => search.current?.focus(), [search])
  const kept = useKeptFocus(enter)
  useLayoutEffect(() => {
    if (!isShown) return
    setWanted(undefined)
    ;(toEfforts() ?? search.current)?.focus()
  })
  useLayoutEffect(() => { list.current?.children[active]?.scrollIntoView({ block: 'nearest' }) }, [active, query, withOld, tab])

  function look(agent: ChatAgentKind) {
    setTab(agent)
    setQuery('')
    setAt(Math.max(0, modelRows(chat, agent, '', withOld).rows.findIndex(({ isChosen }) => isChosen)))
  }
  async function choose(row: ModelRow) {
    // The effort of the model in use stays as it is.
    if (row.agent === aimed?.agent && row.id === aimed.model?.id) return (toEfforts() ?? search.current)?.focus()
    setWanted(row)
    const { agent, id: model, name } = row
    const done = await act({ kind: 'chooseModel', agent, model })
    setFailed(!done)
    if (!done) return setWanted(now => now === row ? undefined : now)
    setTab(agent)
    say('Modelo: ' + name)
  }
  async function level(effort: ChatEffort) {
    setFailed(!await act({ kind: 'chooseModel', agent: aimed!.agent, model: aimed!.model?.id, effort: effort === aimed!.effort ? undefined : effort }))
  }
  function use(i: number) {
    if (i < rows.length) void choose(rows[i])
    else if (hasOld) setWithOld(!withOld)
  }

  // Before anything else hears it, because the name of a button over it would take the key only for itself.
  function onKeyDownCapture(event: KeyboardEvent) {
    if (event.key !== 'Escape' || event.nativeEvent.isComposing) return
    event.preventDefault()
    event.stopPropagation()
    close()
  }
  function onKeyDown(event: KeyboardEvent<HTMLDivElement>) {
    // The Sala and the chat hear the keys of the whole window.
    event.stopPropagation()
    if (event.nativeEvent.isComposing) return
    const { key } = event, target = event.target as HTMLElement
    // The Enter that opened the list or chose a model may still be held, and the focus is already in another part.
    if (event.repeat && (key === 'Enter' || key === ' ' && target !== search.current)) return event.preventDefault()
    const step = { ArrowDown: 1, ArrowUp: -1 }[key]
    const go = (next?: HTMLElement | null) => {
      if (!next) return
      event.preventDefault()
      next.focus()
    }
    if (key === 'Tab') {
      const stops = [...box.current!.querySelectorAll<HTMLElement>('button:not([tabindex="-1"]), input, [role="radio"][tabindex="0"]')]
      return go(stops[(stops.indexOf(target) + (event.shiftKey ? -1 : 1) + stops.length) % stops.length])
    }
    if (target === search.current) {
      if (step || key === 'Enter') event.preventDefault()
      if (step && count) setAt((active + step + count) % count)
      else if (key === 'Enter' && count) use(active)
      else if (key === 'ArrowLeft' && !query) go(part('[aria-pressed][tabindex="0"]'))
      else if (key === 'ArrowRight' && search.current.selectionStart === query.length) go(toEfforts())
    } else if (target.role === 'radio') {
      const all = [...target.parentElement!.children] as HTMLElement[], place = all.indexOf(target)
      if (step) {
        const next = (place + step + all.length) % all.length
        go(all[next])
        void level(efforts![next])
      } else if (key === ' ' || key === 'Enter') {
        event.preventDefault()
        void level(efforts![place])
      } else if (key === 'ArrowLeft') go(search.current)
    } else if (target.ariaPressed !== null) {
      if (step) {
        const next = (agents.indexOf(seen) + step + agents.length) % agents.length
        look(agents[next].agent)
        go(target.parentElement!.querySelectorAll<HTMLElement>('button')[next])
      } else if (key === 'ArrowRight') go(search.current)
    }
  }
  /** What happens in here is not of the chat, which has its own rules for the focus. */
  const alone = (then: (event: SyntheticEvent) => void) => (event: SyntheticEvent) => {
    event.stopPropagation()
    then(event)
  }
  const option = 'flex min-h-control cursor-pointer items-center gap-2 rounded-sm px-2 py-1 [&_svg]:size-4 [&_svg]:shrink-0 '
  return <div ref={box} data-slot="chat-models" onKeyDownCapture={onKeyDownCapture} onKeyDown={onKeyDown}
    onFocus={alone(kept.onFocus)} onClick={alone(kept.onClick)} onBlur={alone(kept.onBlur)}
    className="flex h-[18lh] min-h-0 w-[66ch] max-w-full flex-col">
    <div className={'grid min-h-0 flex-1 ' + (away ? 'grid-cols-[auto_minmax(0,1fr)]' : 'grid-cols-[auto_minmax(0,1fr)_min(20ch,40%)]')}>
      <div role="toolbar" aria-label="IA" aria-orientation="vertical" className="flex flex-col gap-1 border-r border-border bg-background p-1">
        {agents.map(({ agent, ready, problem }) => {
          const name = agentNames[agent] + (ready ? '' : problem ? ', não está pronto' : ', verificando'), here = !searching && agent === tab
          return <Tooltip key={agent} text={name} side="left">
            <button type="button" aria-label={name} aria-pressed={here} tabIndex={agent === tab ? 0 : -1} onClick={() => look(agent)}
              className={'relative flex size-control cursor-pointer items-center justify-center rounded-sm hover:bg-secondary ' + (here ? 'bg-secondary' : '')}>
              <span className={ready ? '' : 'opacity-60'}><AgentIcon agent={agent} /></span>
              {here && <span className="absolute inset-y-2 right-0 w-[2px] rounded-[1px] bg-primary" />}
              {!ready && <TriangleAlert className="absolute right-0 bottom-0 size-3 text-muted-foreground" />}
            </button>
          </Tooltip>
        })}
      </div>
      <div className="flex min-h-0 flex-col">
        <label className="flex items-center gap-2 border-b border-border px-3 text-muted-foreground focus-within:[outline:2px_solid_var(--focus)] focus-within:[outline-offset:-2px] [&_svg]:size-4 [&_svg]:shrink-0"><Search />
          <input ref={search} role="combobox" aria-label="Buscar modelo" placeholder="Buscar modelo" autoComplete="off" spellCheck={false} value={query}
            aria-expanded={!away} aria-controls={id} aria-autocomplete="list" aria-activedescendant={!away && count ? id + active : undefined}
            onChange={({ target }) => {
              setQuery(target.value)
              setAt(0)
            }} className="min-h-control w-full min-w-0 text-foreground outline-none placeholder:text-muted-foreground" /></label>
        {away ? <div className="m-auto flex flex-col items-center gap-3 overflow-y-auto p-4">
          {seen.problem?.code ? <>
            <strong className="flex items-center gap-2 font-semibold"><AgentIcon agent={tab} />{agentNames[tab]}</strong>
            <span className="text-muted-foreground">{stateText(seen)}</span>
            {solution && <Button onClick={() => openGuide(tab)}>{solution}</Button>}
          </> : seen.problem ? <>
            <ChatLine icon={CircleX} look="text-destructive">{problemText(seen.problem)}</ChatLine>
            {seen.problem.actions.includes('checkAgents') && <Button variant="outline" onClick={() => act({ kind: 'checkAgents' })}>Verificar de novo</Button>}
          </> : <ChatLine icon={LoaderCircle} look={spinning}>{`Verificando o ${agentNames[tab]}…`}</ChatLine>}
        </div> : <div ref={list} id={id} role="listbox" aria-label="Modelos" className="min-h-0 flex-1 overflow-y-auto p-1">
          {rows.map((row, i) => <div key={row.agent + row.id + row.name} id={id + i} role="option" aria-selected={row.isChosen}
            // The search would lose the focus.
            onMouseDown={event => event.preventDefault()} onMouseMove={() => setAt(i)} onClick={() => use(i)}
            className={option + (i === active ? 'bg-secondary' : '')}>
            <AgentIcon agent={row.agent} />
            <span className="flex min-w-0 flex-wrap items-center gap-x-2">
              <span className="min-w-0 wrap-anywhere">{row.name}<span className="sr-only">, {agentNames[row.agent]}</span></span>
              {row.isDefault && <span className="rounded-sm border border-input px-1 text-sm text-muted-foreground">Padrão</span>}
            </span>
            {row.isChosen && <Check className="ml-auto text-primary" />}
          </div>)}
          {hasOld && <div id={id + rows.length} role="option" aria-selected={false} onMouseDown={event => event.preventDefault()}
            onMouseMove={() => setAt(rows.length)} onClick={() => use(rows.length)}
            className={option + 'text-muted-foreground ' + (active === rows.length ? 'bg-secondary' : '')}>
            {withOld ? <ChevronUp /> : <ChevronDown />}{withOld ? 'Mostrar menos' : 'Mostrar antigos'}</div>}
          {!count && <p className="p-4 text-center text-muted-foreground">Nenhum modelo encontrado.</p>}
        </div>}
      </div>
      {!away && <div className="min-h-0 overflow-y-auto border-l border-border bg-background p-1">{efforts && <>
        <p id={id + 'effort'} className="px-2 py-1 text-sm text-muted-foreground">Esforço
          <strong className="block font-semibold text-foreground wrap-anywhere">{used?.name ?? openRouterDefaultModel}</strong></p>
        {efforts.length ? <div role="radiogroup" aria-labelledby={id + 'effort'}>{efforts.map((effort, i) => {
          const isOn = aimed!.effort === effort
          return <Tooltip key={effort} text={isOn ? isAgain : undefined} side="right">
            <div role="radio" aria-checked={isOn} aria-describedby={isOn ? id + 'again' : undefined} tabIndex={isOn || !aimed!.effort && !i ? 0 : -1}
              onClick={() => void level(effort)} className={option + 'hover:bg-secondary ' + (isOn ? 'bg-secondary' : '')}>
              <Bars effort={effort} />{effortNames[effort]}{isOn && <Check className="ml-auto text-primary" />}</div>
          </Tooltip>
        })}</div> : <p className="px-2 py-1 text-sm text-muted-foreground">{aimedOpenRouter ? 'Sem esforço neste agente.' : 'Este modelo não tem níveis.'}</p>}
        <span hidden id={id + 'again'}>{isAgain}</span>
      </>}</div>}
    </div>
    <p role="status" className={note ? 'border-t border-border px-3 py-2 text-sm text-muted-foreground' : 'sr-only'}>{note}</p>
  </div>
}
