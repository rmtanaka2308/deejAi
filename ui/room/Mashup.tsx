import { ArrowLeft, ArrowRightLeft, AudioLines, Check, ChevronUp, Layers, Mic } from 'lucide-react'
import { createContext, memo, use, useLayoutEffect, useRef, useState } from 'react'
import { NativeSelect } from '../components/NativeSelect'
import { Action } from './Action'
import { IconButton } from './IconButton'
import { songColors } from './songColors'
import type { MashupPair, MashupWork, RoomAction, Song } from './state'
import { SuggestionKind } from './Suggestion'
import { mashupOf, mashupStep } from './texts'

type Act = { act: (action: RoomAction) => void }
type Pair = Omit<MashupPair, 'reason'>

const sides = { voice: { name: 'Voz', icon: Mic }, base: { name: 'Base', icon: AudioLines } }

/** The button that the person pressed left the page, and the next Space would pause the music. */
const isFocusLost = () => document.activeElement === document.body

/** Written, because no drawing says what a mashup is. `busy` is why another one cannot start now. */
export const MashupButton = ({ busy, act }: Act & { busy?: string }) =>
  <Action className="mashup" blocked={busy} quiet data-tip={busy} onClick={() => act({ type: 'chooseMashup' })}><Layers />Mashup</Action>

/** Chooses the two songs of a mashup, in the place of the queue. Drawn again only when the songs or the pairs change. */
export const MashupChoice = memo(function MashupChoice({ pairs, mashups = [], songs, act, say }: Act & {
  pairs: MashupPair[], mashups?: string[], songs: Song[], say: (text: string) => void
}) {
  const voices = useRef<HTMLSelectElement>(null)
  useLayoutEffect(() => { if (isFocusLost()) voices.current!.focus() }, [])
  // What the person sees does not change by itself. While no pair fits, the first one that does comes in.
  const [asked, setAsked] = useState<Pair | undefined>(pairs[0])
  if (!asked && pairs.length) setAsked(pairs[0])
  const originals = songs.filter(({ id }) => !mashups.includes(id))
  // With nothing but mashups, the engine says that they do not go in another one.
  const options = originals.length ? originals : songs
  const here = (pair?: Pair) => pair && [pair.voiceId, pair.baseId].every(id => options.some(song => song.id === id)) ? pair : undefined
  // With a single song, the engine says that it takes two.
  const { voiceId, baseId } = here(asked) ?? here(pairs[0]) ?? { voiceId: options[0].id, baseId: (options[1] ?? options[0]).id }
  const name = (id: string) => songs.find(song => song.id === id)?.name ?? ''
  const color = songColors(songs)
  const close = () => act({ type: 'cancelMashup' })

  const list = (side: keyof typeof sides, chosen: string, other: string, pick: (id: string) => void) => {
    const { name, icon: Icon } = sides[side]
    return <label className="part" style={{ color: color({ id: chosen }) }}><Icon />{name}
      <NativeSelect ref={side === 'voice' ? voices : undefined} aria-label={`Escolher ${name.toLowerCase()}`} value={chosen}
        onChange={event => pick(event.target.value)}>
        {options.map(({ id, name }) => <option key={id} value={id} disabled={id === other}>{name}</option>)}
      </NativeSelect></label>
  }
  return <section className="panel mix" aria-label="Mashup" onKeyDown={event => { if (event.key === 'Escape') close() }}>
    <div className="row">
      <IconButton icon={ArrowLeft} name="Voltar à fila" onClick={close} />
      <h2 className="title">Mashup</h2><small>Voz de uma música sobre a base de outra</small>
    </div>
    <div className="row">
      {list('voice', voiceId, baseId, voiceId => setAsked({ voiceId, baseId }))}
      <IconButton icon={ArrowRightLeft} name="Inverter voz e base" onClick={() => {
        setAsked({ voiceId: baseId, baseId: voiceId })
        // The lists change, but the focus stays here.
        say(mashupOf(name(baseId), name(voiceId)) + '.')
      }} />
      {list('base', baseId, voiceId, baseId => setAsked({ voiceId, baseId }))}
      <button type="button" className="primary push" onClick={() => act({ type: 'makeMashup', voiceId, baseId })}>
        <Check />Aceitar mashup</button>
    </div>
    {pairs.length ? <h3>Sugestões</h3> : <p className="soft">Nenhum par combina por enquanto. Adicione mais músicas.</p>}
    {pairs.length > 0 && <ul className="strip">{pairs.map(pair => {
      const isChosen = pair.voiceId === voiceId && pair.baseId === baseId
      const names = { voice: name(pair.voiceId), base: name(pair.baseId) }
      return <li key={pair.voiceId + pair.baseId} className={isChosen ? 'chosen' : undefined}>
        <div className="grow">
          <SuggestionKind kind="mashup" />
          {(['voice', 'base'] as const).map(side => {
            const { name, icon: Icon } = sides[side]
            return <div className="part" key={side} style={{ color: color({ id: pair[`${side}Id`] }) }}><Icon />
              <span className="spoken">{name} de</span><strong className="name">{names[side]}</strong></div>
          })}
          <small>{pair.reason}</small>
        </div>
        {isChosen ? <Check className="accent" role="img" aria-label="Par escolhido" />
          : <IconButton icon={ChevronUp} name={`Escolher ${names.voice} sobre ${names.base}`} tip="Escolher este par" onClick={() => {
            setAsked(pair)
            // This button leaves.
            voices.current!.focus()
          }} />}
      </li>
    })}</ul>}
  </section>
})

/** The mashup that is being made. It is not a prop of the queue, or each step of its progress would draw all the songs. */
export const MashupNow = createContext<MashupWork | undefined>(undefined)

/** The work, from the download of the model to the new song in the queue. Its end is a notice. */
export function MashupProgress({ act }: Act) {
  const work = use(MashupNow)
  return work && <Work work={work} act={act} />
}

function Work({ work, act }: Act & { work: MashupWork }) {
  const row = useRef<HTMLDivElement>(null)
  // Not on Cancelar, or the same key once more would throw the work away.
  useLayoutEffect(() => { if (isFocusLost()) row.current!.focus() }, [])
  const percent = Math.round(work.progress * 100), step = mashupStep(work)
  return <div ref={row} tabIndex={-1} role="group" aria-label={step} className="panel job row">
    <Layers />
    <div className="grow name"><strong>{step}</strong>
      <small className="below">{mashupOf(work.voice, work.base)}{work.step === 'separating' && ' · Menos de 1 min por música.'}</small></div>
    <div className="row push">
      <progress aria-label={step} value={percent} max={100} />
      <span className="number">{percent}%</span>
      <button type="button" onClick={() => act({ type: 'cancelMashup' })}>Cancelar</button>
    </div>
  </div>
}
