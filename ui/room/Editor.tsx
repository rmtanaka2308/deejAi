import { useId, useLayoutEffect, useRef, useState } from 'react'
import { Action } from './Action'
import { applyDraft, closest, editKey } from './rules'
import type { QueuedSong, RoomAction, RoomState, Transition, TransitionType } from './state'
import { Suggestion } from './Suggestion'
import { longTransition, seconds, transitions } from './texts'

const types = Object.keys(transitions) as TransitionType[]

/** Changes the type and the duration of the transition into `song`. Give it the song id as key, so each one starts fresh. */
export function Editor({ editor, song, act, say }: {
  editor: NonNullable<RoomState['editor']>, song: QueuedSong
  act: (action: RoomAction) => void, say: (text: string) => void
}) {
  const { from, transition, choices } = editor
  const id = useId()
  const first = useRef<HTMLSelectElement>(null)
  useLayoutEffect(() => first.current?.focus(), [])
  const [inside, setInside] = useState(true)
  // What the person asked for, missing until the first change by hand. It keeps the last duration picked,
  // so going through the types with the arrows and coming back does not shorten the transition.
  const [asked, setAsked] = useState<Pick<Transition, 'type' | 'beats'>>()
  // The durations that fit can change while the music plays.
  const draft = asked ? closest(editor, asked.type, asked.beats) : transition
  const { durations, reason, blocked } = choices[draft.type]
  const suggestion = song.blocked ? undefined : editor.suggestion

  function changeType(type: TransitionType) {
    const next = { type, beats: asked?.beats ?? transition.beats }
    setAsked(next)
    const length = closest(editor, type, next.beats).seconds
    say(transitions[type].help + (length ? ` Duração: ${seconds(length)}.` : ''))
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
    <h3 className="title name" id={id}>Transição · {from} → {song.name}</h3>
    <div className="row">
      <label>Tipo <select ref={first} value={draft.type} aria-describedby={id + 'type'}
        onChange={event => changeType(event.target.value as TransitionType)}>
        {types.map(type => <option key={type} value={type} disabled={!!choices[type].blocked}>{transitions[type].name}</option>)}
      </select></label>
      {durations.length > 0 && <label>Duração <select value={draft.beats} aria-describedby={reason && id + 'duration'}
        onChange={event => setAsked({ type: draft.type, beats: Number(event.target.value) })}>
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
