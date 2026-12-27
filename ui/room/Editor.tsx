import { createLucideIcon } from 'lucide-react'
import { useId, useLayoutEffect, useRef, useState } from 'react'
import { Action } from './Action'
import { IconButton } from './IconButton'
import { applyDraft, changeType, closest, editKey } from './rules'
import type { QueuedSong, RoomAction, RoomState, Transition, TransitionType } from './state'
import { Suggestion } from './Suggestion'
import { longTransition, orderWaits, seconds, transitions } from './texts'

const types = Object.keys(transitions) as TransitionType[]

/** The library has none of these, so they follow its lines: the same rows of the queue, held or being arranged. */
const rows = ['M3 5h8', 'M3 12h8', 'M3 19h8'].map((d): ['path', Record<string, string>] => ['path', { d, key: d }])
const QueueWaits = createLucideIcon('queue-waits', [...rows, ['path', { d: 'M16 6v12M20 6v12', key: 'pause' }]])
const QueueGoesOn = createLucideIcon('queue-goes-on', [...rows, ['path', { d: 'M18 5v14m-3-11 3-3 3 3m-6 8 3 3 3-3', key: 'arrows' }]])

/** Changes the type and the duration of the transition into `song`. Give each opening its own key, so it starts fresh. */
export function Editor({ editor, song, automaticOrder, act, say }: {
  editor: NonNullable<RoomState['editor']>, song: QueuedSong, automaticOrder?: boolean
  act: (action: RoomAction) => void, say: (text: string) => void
}) {
  const { from, transition, choices } = editor
  const id = useId()
  const first = useRef<HTMLSelectElement>(null)
  useLayoutEffect(() => first.current?.focus(), [])
  const [inside, setInside] = useState(true)
  // Missing until the first change by hand.
  const [asked, setAsked] = useState<Transition>()
  // The last duration chosen by hand. Going through the types with the arrows does not change it.
  const [picked, setPicked] = useState<Transition>()
  // The durations that fit can change while the music plays.
  const draft = closest(editor, asked ?? transition)
  const { durations, reason, blocked } = choices[draft.type]
  const suggestion = song.blocked ? undefined : editor.suggestion

  function pickType(type: TransitionType) {
    const next = changeType(editor, type, picked)
    setAsked(next)
    say(transitions[type].help + (next.seconds ? ` Duração: ${seconds(next.seconds)}.` : ''))
  }

  function pickDuration(beats: number) {
    const next = { type: draft.type, ...durations.find(d => d.beats === beats)! }
    setAsked(next)
    setPicked(next)
  }

  return <section className="panel editor stack" aria-labelledby={id} data-song={song.id}
    onFocus={() => setInside(true)}
    onBlur={event => { if (!event.currentTarget.contains(event.relatedTarget)) setInside(false) }}
    onKeyDown={event => {
      const action = editKey(event, { suggestion, touched: !!asked })
      if (!action) return
      event.preventDefault()
      act(action === 'cancel' ? { type: 'cancelTransition' } : action)
    }}>
    <div className="heading">
      <h3 className="title name grow" id={id}>Transição · {from} → {song.name}</h3>
      {automaticOrder && editor.orderWaits !== undefined && <IconButton icon={editor.orderWaits ? QueueWaits : QueueGoesOn}
        name={orderWaits.name} tip={editor.orderWaits ? orderWaits.on : orderWaits.off} aria-pressed={editor.orderWaits}
        onClick={() => act({ type: 'setOrderWaits', on: !editor.orderWaits })}
        // Here Tab only goes on, and never accepts the suggestion.
        onKeyDown={event => { if (event.key === 'Tab') event.stopPropagation() }}>
        {editor.orderWaits && <span className="dot" />}</IconButton>}
    </div>
    <div className="row">
      <label>Tipo <select ref={first} value={draft.type} aria-describedby={id + 'type'}
        onChange={event => pickType(event.target.value as TransitionType)}>
        {types.map(type => <option key={type} value={type} disabled={!!choices[type].blocked}>{transitions[type].name}</option>)}
      </select></label>
      {durations.length > 0 && <label>Duração <select value={draft.beats} aria-describedby={reason && id + 'duration'}
        onChange={event => pickDuration(Number(event.target.value))}>
        {durations.map(({ beats, seconds: length }) => <option key={beats} value={beats}>{seconds(length)}</option>)}
      </select></label>}
      {reason && <small id={id + 'duration'}>{reason}</small>}
      <div className="row">
        <Action className="primary" blocked={song.blocked ?? blocked} onClick={() => act(applyDraft(editor, draft))}>
          Aplicar</Action>
        <button type="button" onClick={() => act({ type: 'cancelTransition' })}>Cancelar</button>
      </div>
    </div>
    <div id={id + 'type'}>
      <p>{transitions[draft.type].help}</p>
      {types.map(type => choices[type].blocked &&
        <small className="below" key={type}>{transitions[type].name} não está disponível. {choices[type].blocked}</small>)}
    </div>
    {suggestion && <Suggestion id={suggestion.id} keys={inside && !asked} act={act}>
      Sugestão · {longTransition(suggestion.transition)}. {suggestion.reason}</Suggestion>}
  </section>
}
