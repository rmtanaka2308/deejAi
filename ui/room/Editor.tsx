import { AudioLines, Check, createLucideIcon, Layers, Mic, X } from 'lucide-react'
import { useId, useLayoutEffect, useRef, useState, type MouseEvent } from 'react'
import { IconButton } from './IconButton'
import { Picture, room, start } from './Picture'
import { Radios } from './Radios'
import { applyDraft, changeType, closest, editKey, type EditorDraft } from './rules'
import type { QueuedSong, RoomAction, RoomState, Transition, TransitionType } from './state'
import { SuggestionKind } from './Suggestion'
import { mashupChoice, mashupTip, orderWaits, seconds, transitions, typeTip } from './texts'
import { transitionIcons } from './TransitionIcons'

const types = Object.keys(transitions) as TransitionType[]
type ChoiceType = TransitionType | 'mashup'

/** The library has none of these, so they follow its lines: the same rows of the queue, held or being arranged. */
const rows = ['M3 5h8', 'M3 12h8', 'M3 19h8'].map((d): ['path', Record<string, string>] => ['path', { d, key: d }])
const QueueWaits = createLucideIcon('queue-waits', [...rows, ['path', { d: 'M16 6v12M20 6v12', key: 'pause' }]])
const QueueGoesOn = createLucideIcon('queue-goes-on', [...rows, ['path', { d: 'M18 5v14m-3-11 3-3 3 3m-6 8 3 3 3-3', key: 'arrows' }]])

/**
 * Where each duration is, from 0 to 1 of the room of the longest one. They are kept apart, so that each one can be
 * pressed, also when two of them are almost the same.
 */
function placesOf(durations: { seconds: number }[]) {
  const places: number[] = []
  for (let i = durations.length - 1; i >= 0; --i)
    places[i] = i === durations.length - 1 ? 1 : Math.min(durations[i].seconds / durations.at(-1)!.seconds, places[i + 1] - 0.25)
  return places
}

/** Changes the type and the duration of the transition into `song`. Give each opening its own key, so it starts fresh. */
export function Editor({ editor, song, automaticOrder, act, say }: {
  editor: NonNullable<RoomState['editor']>, song: QueuedSong, automaticOrder?: boolean
  act: (action: RoomAction) => void, say: (text: string) => void
}) {
  const { from, transition, choices, mashup } = editor
  const id = useId()
  const section = useRef<HTMLElement>(null)
  // Tipo comes before Duração.
  useLayoutEffect(() => section.current?.querySelector<HTMLElement>('[aria-checked="true"]')?.focus(), [])
  const [inside, setInside] = useState(true)
  const [onWaits, setOnWaits] = useState(false)
  // Missing until the first change by hand.
  const [asked, setAsked] = useState<EditorDraft>()
  // The last duration chosen by hand. Going through the types with the arrows does not change it.
  const [picked, setPicked] = useState<Transition>()
  const isMashup = asked === 'mashup' || (!asked && !!mashup?.bridgeId)
  // The durations that fit can change while the music plays.
  const draft = closest(editor, asked && asked !== 'mashup' ? asked : transition)
  const { durations, reason, blocked } = isMashup ? { durations: [], reason: undefined, blocked: mashup?.blocked } : choices[draft.type]
  const suggestion = song.blocked || mashup?.bridgeId ? undefined : editor.suggestion
  const places = placesOf(durations), chosen = durations.findIndex(({ beats }) => beats === draft.beats)
  const mashupNote = isMashup
    ? (mashup?.bridgeId ? `Voz de ${from} sobre a base de ${song.name}. Escolha outra transição acima para tirar o mashup.`
      : mashup?.reason ? `${mashupChoice.help} ${mashup.reason}` : mashupChoice.help)
    : undefined
  const written = song.blocked ?? blocked ?? (isMashup ? mashupNote : reason)
  const help = written && id + 'why'

  function pickType(type: ChoiceType) {
    if (type === 'mashup') {
      setAsked('mashup')
      return
    }
    const next = changeType(editor, type, picked)
    setAsked(next)
    // The type says the rest by itself, when it gets the focus.
    if (next.seconds) say(`Duração: ${seconds(next.seconds)}.`)
  }

  function pickDuration(beats: number) {
    const next = { type: draft.type, ...durations.find(d => d.beats === beats)! }
    setAsked(next)
    setPicked(next)
  }

  const keys = inside && !asked
  const tabKey = keys && !onWaits
  const answer = (type: 'acceptSuggestion' | 'dismissSuggestion') => ({
    className: 'answer',
    // Taking the focus would hide the names of the keys under the pointer, before the click.
    onMouseDown: (event: MouseEvent) => event.preventDefault(),
    onClick: () => act({ type, suggestionId: suggestion!.id }),
  })
  const Suggested = suggestion && transitionIcons[suggestion.transition.type]

  return <section ref={section} className="panel editor" aria-labelledby={id} data-song={song.id} data-tip-outside=""
    onFocus={() => setInside(true)}
    onBlur={event => { if (!event.currentTarget.contains(event.relatedTarget)) setInside(false) }}
    onKeyDown={event => {
      const action = editKey(event, { suggestion, touched: !!asked })
      if (!action) return
      event.preventDefault()
      act(action === 'cancel' ? { type: 'cancelTransition' } : action)
    }}>
    <h3 className="spoken" id={id}>Transição · {from} → {song.name}</h3>
    {automaticOrder && editor.orderWaits !== undefined && <IconButton icon={editor.orderWaits ? QueueWaits : QueueGoesOn}
      name={orderWaits.name} tip={editor.orderWaits ? orderWaits.on : orderWaits.off} aria-pressed={editor.orderWaits}
      className="icon waits" onClick={() => act({ type: 'setOrderWaits', on: !editor.orderWaits })}
      onFocus={() => setOnWaits(true)} onBlur={() => setOnWaits(false)}
      // Here Tab only goes on, and never accepts the suggestion.
      onKeyDown={event => { if (event.key === 'Tab') event.stopPropagation() }}>
      {editor.orderWaits && <span className="dot" />}</IconButton>}
    <div className="kind">
      <Radios label="Tipo" className="types" value={isMashup ? 'mashup' : draft.type} pick={pickType} describedBy={help} options={[
        ...types.map(type => {
          const Icon = transitionIcons[type], { blocked } = choices[type]
          return { value: type as ChoiceType, name: transitions[type].name, help: transitions[type].help, tip: typeTip(type, blocked), blocked, children: <Icon /> }
        }),
        ...mashup ? [{
          value: 'mashup' as ChoiceType,
          name: mashupChoice.name,
          help: mashup.reason ? `${mashupChoice.help} ${mashup.reason}` : mashupChoice.help,
          tip: mashupTip(mashup),
          blocked: mashup.blocked,
          children: <Layers />,
        }] : [],
      ]} />
      <strong aria-hidden="true">{isMashup ? mashupChoice.name : transitions[draft.type].name}</strong>
    </div>
    <div>
      <div className={isMashup ? 'stage mashup-stage' : 'stage'}>
        {isMashup ? <div className="mashup-visual" aria-hidden="true">
          <span className="part"><Mic />Voz</span>
          <Layers className="accent" />
          <span className="part"><AudioLines />Base</span>
        </div> : <Picture type={draft.type} length={places[chosen] ?? 1} />}
        <span aria-hidden="true">{from}</span><span aria-hidden="true">{song.name}</span>
        {!isMashup && reason && <span className="wall" />}
      </div>
      <div className={isMashup ? 'axis full' : 'axis'}>
        {durations.length > 0 && <Radios label="Duração" className="stops" value={draft.beats} pick={pickDuration} describedBy={help}
          options={durations.map(({ beats, seconds: length }, i) => ({ value: beats, name: seconds(length),
            style: { left: start + room * places[i] + '%' }, children: length + ' s' }))} />}
        {written && <small id={help}>{written}</small>}
      </div>
    </div>
    <div className="finish">
      <IconButton icon={Check} name="Aplicar" className="icon primary" blocked={song.blocked ?? blocked}
        onClick={() => act(applyDraft(editor, isMashup ? 'mashup' : draft))} />
      <IconButton icon={X} name="Cancelar" className="icon framed" onClick={() => act({ type: 'cancelTransition' })} />
    </div>
    {suggestion && Suggested && <div className="offer" role="group" aria-label="Sugestão de transição">
      <SuggestionKind kind="transition" /><Suggested />
      <div className="grow"><strong>{transitions[suggestion.transition.type].name}
        {suggestion.transition.seconds > 0 && ` · ${suggestion.transition.seconds} s`}</strong> <small>{suggestion.reason}</small></div>
      <IconButton icon={Check} name={'Aceitar' + (tabKey ? ' · Tab' : '')} tip="Aceitar a sugestão" {...answer('acceptSuggestion')}>
        {tabKey && <kbd>Tab</kbd>}</IconButton>
      <IconButton icon={X} name={'Dispensar' + (keys ? ' · Esc' : '')} tip="Dispensar a sugestão" {...answer('dismissSuggestion')}>
        {keys && <kbd>Esc</kbd>}</IconButton>
    </div>}
  </section>
}
