import { ArrowLeft, ArrowRightLeft, AudioLines, Check, ChevronUp, Layers, Mic } from 'lucide-react'
import { createContext, memo, use, useLayoutEffect, useRef, useState } from 'react'
import { NativeSelect } from '../components/NativeSelect'
import { Action } from './Action'
import type { AudioOutputsState, CueSliceRequest } from './audioCue'
import { IconButton } from './IconButton'
import { MashupEnd, voiceKey, type MashupEndPick } from './MashupEnd'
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
export const MashupChoice = memo(function MashupChoice({
  pairs, mashups = [], songs, currentId, nextId, playbackPosition, audioState, onPlayCue, onStopCue, act, say,
}: Act & {
  pairs: MashupPair[]
  mashups?: string[]
  songs: Song[]
  currentId?: string
  nextId?: string
  playbackPosition?: number
  audioState?: AudioOutputsState | null
  onPlayCue?: (request: CueSliceRequest) => Promise<AudioOutputsState | null>
  onStopCue?: () => Promise<AudioOutputsState | null>
  say: (text: string) => void
}) {
  const panel = useRef<HTMLElement>(null)
  const voices = useRef<HTMLSelectElement>(null)
  useLayoutEffect(() => {
    if (!isFocusLost()) return
    if (voices.current && !voices.current.disabled) voices.current.focus()
    else panel.current?.querySelector<HTMLElement>('button:not([aria-disabled="true"]), select:not(:disabled)')?.focus()
  }, [])
  const byId = new Map(songs.map(song => [song.id, song]))
  const excluded = new Set(mashups)
  const originals = [...byId.values()].filter(({ id }) => !excluded.has(id))
  const here = (pair?: Pair) => pair && pair.voiceId !== pair.baseId &&
    [pair.voiceId, pair.baseId].every(id => byId.has(id) && !excluded.has(id)) ? pair : undefined
  const validPairs = pairs.filter(pair => here(pair))
  // What the person sees does not change by itself. While no pair fits, the first one that does comes in.
  const [asked, setAsked] = useState<Pair | undefined>(validPairs[0])
  if (!asked && validPairs.length) setAsked(validPairs[0])
  const { voiceId, baseId } = here(asked) ?? here(validPairs[0]) ?? {
    voiceId: originals[0]?.id ?? '',
    baseId: originals[1]?.id ?? '',
  }
  const voice = byId.get(voiceId)
  const [endPick, setEndPick] = useState<MashupEndPick>()
  const [short, setShort] = useState(false)
  // The end of one voice says nothing of another.
  if (endPick && (!voice || endPick.key !== voiceKey(voice))) setEndPick(undefined)
  const nowRaw = currentId ? byId.get(currentId) : undefined
  const nextDuplicate = !!nextId && nextId === currentId
  const nextRaw = nextId && !nextDuplicate ? byId.get(nextId) : undefined
  const nowIsMashup = !!nowRaw && excluded.has(nowRaw.id)
  const nextIsMashup = !!nextRaw && excluded.has(nextRaw.id)
  const nowSong = nowRaw && !nowIsMashup ? nowRaw : undefined
  const nextSong = nextRaw && !nextIsMashup ? nextRaw : undefined
  const shortcutIds = new Set([nowSong?.id, nextSong?.id].filter((id): id is string => !!id))
  // Valid shortcut songs live exclusively in the shortcut buttons so neither appears duplicated in the selects.
  const manualOptions = originals.filter(({ id }) => !shortcutIds.has(id))
  const name = (id: string) => byId.get(id)?.name ?? ''
  const color = songColors([...byId.values()])
  const missing = originals.length < 2 ? 'Adicione duas músicas originais para criar um mashup.' : undefined
  const close = () => act({ type: 'cancelMashup' })

  const selector = (side: keyof typeof sides, chosen: string, other: string, pick: (id: string) => void) => {
    const { name: sideName, icon: Icon } = sides[side]
    const otherSide = side === 'voice' ? 'base' : 'voz'
    const isManualChosen = manualOptions.some(song => song.id === chosen)
    const origin = chosen === nowSong?.id ? 'Tocando agora' : chosen === nextSong?.id ? 'Próxima' : undefined
    const shortcut = (kind: 'now' | 'next') => {
      const isNow = kind === 'now'
      const label = isNow ? 'Tocando agora' : 'Próxima'
      const raw = isNow ? nowRaw : nextRaw
      const isMashup = isNow ? nowIsMashup : nextIsMashup
      const duplicate = !isNow && nextDuplicate
      const song = raw && !isMashup ? raw : undefined
      const blocked = duplicate ? 'É a mesma música que está tocando agora.'
        : !raw ? (isNow ? 'Nenhuma música está tocando agora.' : 'Não há próxima música na fila.')
          : isMashup ? (isNow ? 'A música tocando agora já é um mashup.' : 'A próxima música já é um mashup.')
            : raw.id === other ? `Esta música já está escolhida na ${otherSide}.`
              : undefined
      const detail = duplicate ? 'Mesma da atual' : !raw ? 'Indisponível' : isMashup ? 'É um mashup' : raw.name
      const ariaLabel = song ? `${sideName}: ${label.toLowerCase()}, ${song.name}` : `${sideName}: ${label.toLowerCase()}`
      return <Action key={kind} className="mix-shortcut" aria-label={ariaLabel}
        aria-pressed={song ? chosen === song.id : undefined}
        blocked={blocked} quiet data-tip={blocked}
        onClick={() => {
          if (!song || song.id === chosen) return
          pick(song.id)
          say(mashupOf(side === 'voice' ? song.name : name(other), side === 'base' ? song.name : name(other)) + '.')
        }}>
        <span>{label}</span>
        <small className="name">{detail}</small>
      </Action>
    }
    return <div className="mix-part" role="group" aria-label={sideName}>
      <div className="part" style={{ color: chosen ? color({ id: chosen }) : undefined }}>
        <Icon aria-hidden="true" />
        <span>{sideName}</span>
        <strong className="name">{name(chosen)}</strong>
        {origin && <small className="mix-origin">{origin}</small>}
      </div>
      <div className="mix-shortcuts">
        {shortcut('now')}
        {shortcut('next')}
      </div>
      <NativeSelect ref={side === 'voice' ? voices : undefined} aria-label={`Escolher ${sideName.toLowerCase()}`}
        value={isManualChosen ? chosen : ''} disabled={!manualOptions.length}
        onChange={event => { if (event.target.value) pick(event.target.value) }}>
        {!isManualChosen && <option value="" disabled>{manualOptions.length ? 'Outra música…' : 'Nenhuma outra música'}</option>}
        {manualOptions.map(({ id, name }) => <option key={id} value={id} disabled={id === other}>{name}</option>)}
      </NativeSelect>
    </div>
  }
  return <section ref={panel} className="panel mix" aria-label="Mashup" onKeyDown={event => { if (event.key === 'Escape') close() }}>
    <div className="row">
      <IconButton icon={ArrowLeft} name="Voltar à fila" onClick={close} />
      <h2 className="title">Mashup</h2><small>Voz de uma música sobre a base de outra</small>
      <Action className="primary push" blocked={missing} onClick={() => act({
        type: 'makeMashup', voiceId, baseId, ...endPick && { voiceEndSeconds: endPick.end }, ...short && { short },
      })}>
        <Check />Aceitar mashup</Action>
    </div>
    <div className="mix-controls">
      {selector('voice', voiceId, baseId, voiceId => setAsked({ voiceId, baseId }))}
      <IconButton icon={ArrowRightLeft} name="Inverter voz e base" onClick={() => {
        setAsked({ voiceId: baseId, baseId: voiceId })
        // The lists change, but the focus stays here.
        say(mashupOf(name(baseId), name(voiceId)) + '.')
      }} />
      {selector('base', baseId, voiceId, baseId => setAsked({ voiceId, baseId }))}
    </div>
    {voice && !missing && <MashupEnd
      voice={voice}
      pick={endPick}
      short={short}
      voiceColor={color({ id: voice.id })}
      playbackPosition={voice.id === currentId ? playbackPosition : undefined}
      audioState={audioState}
      onPlayCue={onPlayCue}
      onStopCue={onStopCue}
      pickEnd={setEndPick}
      pickShort={setShort}
    />}
    {validPairs.length ? <h3>Sugestões</h3> : <p className="soft">Nenhum par combina por enquanto. Adicione mais músicas.</p>}
    {validPairs.length > 0 && <ul className="strip">{validPairs.map(pair => {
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
            setEndPick(undefined)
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
