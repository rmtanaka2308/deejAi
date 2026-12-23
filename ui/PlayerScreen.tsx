import { useSyncExternalStore } from 'react'
import { names, slots, timing, track } from './arrangement'
import { errorMessage } from './commands'
import type { createPlayer } from './player'

function time(seconds: number) {
  return Math.floor(seconds / 60) + ':' + String(Math.floor(seconds % 60)).padStart(2, '0')
}

export function PositionSlider({ player, sampleRate, now, end, disabled }: {
  player: ReturnType<typeof createPlayer>
  sampleRate: number
  now: number
  end: number
  disabled: boolean
}) {
  return <input type="range" aria-label="Posição da música"
    aria-valuetext={time(now) + ' de ' + time(end)} min={0} max={Math.floor(end)} value={Math.floor(now)}
    disabled={disabled} onChange={e => player.seek(Number(e.target.value) * sampleRate)} />
}

export function PlayerScreen({ player }: { player: ReturnType<typeof createPlayer> }) {
  const { project: p, transport: t, wanted, files, imports, picking, listed, busy, error, soundError } =
    useSyncExternalStore(player.subscribe, player.snapshot, player.snapshot)
  const ready = p && slots.every(slot => track(p, slot)?.clips.length)
  const playing = t?.state === 'playing'
  const unavailable = soundError || (t?.output === 'unavailable' && errorMessage('AudioUnavailable'))
  const now = t ? (wanted ?? t.sample) / t.sampleRate : 0
  const length = ready ? timing(p) : undefined
  const fade = length && length.fade.end > length.fade.start ? length.fade : undefined
  const end = length ? length.end / p!.sampleRate : 0
  const percent = (sample: number) => sample / length!.end * 100 + '%'
  const disabled = !ready || busy || t?.output !== 'ready'
  return <section className="player">
    <h2>Ouça a passagem entre duas músicas</h2>
    {slots.map(slot => {
      const id = p && track(p, slot)?.clips[0]?.mediaId
      const song = p?.media.find(m => m.id === id)
      const file = id ? files[id] : undefined
      const job = imports[slot]
      const label = names[slot].toLowerCase()
      return <section className="song" key={slot}>
        <h3>{names[slot]}</h3>
        {song && <p>{song.title || file?.name || song.path.split('/').pop()}{song.artist && ' — ' + song.artist}</p>}
        {file?.warning && <p role="alert">{file.warning}</p>}
        {job ? <>
          <p role="status">{job.state === 'done' ? 'Montando a passagem…' : 'Importando…'}
            {job.progress !== undefined && ' ' + Math.round(job.progress * 100) + '%'}</p>
          <button disabled={!job.cancellable} aria-label={'Cancelar importação da ' + label}
            onClick={() => player.cancel(slot)}>Cancelar</button>
        </> : <button disabled={!p || !listed || !!picking} onClick={() => player.choose(slot)}>
          {(song ? 'Trocar a ' : 'Escolher a ') + label}</button>}
      </section>
    })}
    <p className="clock">{time(now)} / {time(end)}</p>
    <div className="position">
      <PositionSlider player={player} sampleRate={t?.sampleRate ?? 0} now={now} end={end}
        disabled={!ready || !t} />
      {fade && <div className="fade" aria-hidden="true"><i style={{ left: percent(fade.start),
        width: percent(fade.end - fade.start) }} /></div>}
    </div>
    {fade && <p className="fade-label">
      Passagem de {time(fade.start / p!.sampleRate)} a {time(fade.end / p!.sampleRate)}</p>}
    <div className="controls">
      <button disabled={disabled || playing} onClick={() => player.control('play')}>Tocar</button>
      <button disabled={!playing || busy} onClick={() => player.control('pause')}>Pausar</button>
      <button disabled={!t || busy || (t.state === 'stopped' && !t.sample)} onClick={() => player.control('stop')}>Parar</button>
      <button disabled={disabled} onClick={() => player.control('preview')}>Ouvir a passagem</button>
    </div>
    <p role="status">{!ready && 'Escolha duas músicas para tocar.'}</p>
    {unavailable && <p role="alert">{unavailable}</p>}
    {error && error !== unavailable && <p role="alert">{error}</p>}
    <p>A batida das duas músicas ainda não é alinhada.</p>
  </section>
}
