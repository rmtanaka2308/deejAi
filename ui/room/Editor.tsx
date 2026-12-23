import { useId, useLayoutEffect, useRef, useState } from 'react'
import { Action } from './Action'
import { applyDraft, changeType, closest, editKey } from './rules'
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
    <h3 className="title name" id={id}>Transição · {from} → {song.name}</h3>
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
