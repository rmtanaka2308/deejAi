import { useEffect, useRef, useState } from 'react'
import { flushSync } from 'react-dom'
import { NativeSelect } from '../components/NativeSelect'
import { fetchLyrics, isLyricsEnabled, setLyricsEnabled, sungLines, type LyricsResult, type SungLine } from './lyrics'
import { Radios } from './Radios'
import type { Song } from './state'
import { clock } from './texts'

/** The engine refuses a mashup shorter than this, and says why. Here the person sees it before asking. */
const shortest = 20
const lengths = { normal: { name: 'Normal', seconds: 30, detail: 'Até uns 30 s' }, short: { name: 'Curto', seconds: 20, detail: 'Perto de 20 s' } }

/** Changes with everything that is asked to LRCLIB, so the lyrics and the end of one song never stay for another. */
export const voiceKey = ({ id, name, artist, seconds }: Song) => JSON.stringify([id, name, artist, seconds])

/** The last line that the mashup sings. `key` is the voice it was chosen for. */
export type MashupLine = SungLine & { key: string }

/** How far the mashup goes, by the lyrics of the voice, and how long it is. */
export function MashupEnd({ voice, line, short, pickLine, pickShort }: {
  voice: Song, line?: MashupLine, short: boolean, pickLine: (line?: MashupLine) => void, pickShort: (short: boolean) => void
}) {
  const { id, name, artist, seconds } = voice, key = voiceKey(voice)
  const select = useRef<HTMLSelectElement>(null)
  const [enabled, setEnabled] = useState(isLyricsEnabled)
  const [found, setFound] = useState<{ key: string, result: LyricsResult }>()
  const [attempt, setAttempt] = useState(0)
  useEffect(() => {
    if (!enabled) return
    // The panel of the lyrics may have turned them off meanwhile, and then nothing else can be sent.
    if (!isLyricsEnabled()) return setEnabled(false)
    const stop = new AbortController()
    const show = (result: LyricsResult) => { if (!stop.signal.aborted) setFound({ key, result }) }
    fetchLyrics({ id, name, artist, seconds }, { signal: stop.signal })
      .then(show, () => show({ status: 'error', message: 'A busca da letra falhou.' }))
    return () => stop.abort()
  }, [enabled, key, id, name, artist, seconds, attempt])

  const result = found?.key === key ? found.result : undefined
  const lines = result?.status === 'synced' ? sungLines(result.lines, seconds) : []
  const length = lengths[short ? 'short' : 'normal']
  // Each of these buttons leaves the page, and the next Space would pause the music.
  function enable() {
    setLyricsEnabled(true)
    flushSync(() => setEnabled(true))
    select.current?.focus()
  }
  function retry() {
    setFound(undefined)
    setAttempt(count => count + 1)
    select.current?.focus()
  }
  function clear() {
    pickLine(undefined)
    select.current?.focus()
  }
  return <div className="mix-end">
    <div className="mix-part mix-lyrics" role="group" aria-label="Até onde vai o mashup">
      <strong aria-hidden="true">Até onde vai o mashup</strong>
      {enabled ? <>
        <NativeSelect ref={select} aria-label="Terminar depois de" aria-describedby="mashup-preview"
          value={line ? lines.findIndex(({ time, text }) => time === line.time && text === line.text) : ''}
          onChange={({ target: { value } }) => pickLine(value === '' ? undefined : { ...lines[Number(value)], key })}>
          <option value="">Até o fim (o app escolhe)</option>
          {lines.map(({ time, text, end }, index) => <option key={index} value={index} disabled={end < shortest}>
            {`${clock(time)} · ${text}${end < shortest ? ' (Curto demais para o mashup)' : ''}`}</option>)}
        </NativeSelect>
        <small role="status">{!result ? 'Buscando a letra…'
          : result.status === 'error' ? result.message + ' O mashup funciona mesmo sem a letra.'
            : lines.length ? 'Escolha o último verso que o mashup canta.'
              : 'Sem letra sincronizada para escolher o fim.'}</small>
        {result?.status === 'error' && <button type="button" onClick={retry}>Buscar de novo</button>}
        {line && <button type="button" onClick={clear}>Limpar escolha</button>}
      </> : <>
        <small>Para escolher pela letra, o app envia nome, autor e duração da música que canta ao LRCLIB, um site de letras.</small>
        <button type="button" onClick={enable}>Ativar letras</button>
      </>}
    </div>
    <div className="mix-part">
      <strong aria-hidden="true">Duração</strong>
      <Radios label="Duração" className="mix-shortcuts" value={short ? 'short' : 'normal'} pick={value => pickShort(value === 'short')}
        options={(['normal', 'short'] as const).map(value => {
          const { name, detail } = lengths[value]
          return { value, name, help: detail, children: <span className="mix-length">{name}<small>{detail}</small></span> }
        })} />
    </div>
    <p id="mashup-preview" className="soft name">
      <strong>Prévia do corte:</strong> {line
        ? `Vai até a linha «${line.text}» (${clock(line.time)}) · cerca de ${Math.min(length.seconds, Math.floor(line.end))} s`
        : `Até o fim · duração ${short ? 'curta' : 'normal'}`}. O áudio é preparado quando você aceitar.
    </p>
  </div>
}
