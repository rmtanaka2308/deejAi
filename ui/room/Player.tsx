import { useId } from 'react'
import { Action } from './Action'
import { seekWaits } from './rules'
import { clock, longTransition, seconds } from './texts'
import type { Playback, QueuedSong, RoomAction, RoomState } from './state'
import { useSeek } from './useSeek'

const plain = Array<number>(240).fill(0.1)

function Wave({ peaks = plain, progress, mixing }: { peaks?: number[], progress: number, mixing: boolean }) {
  const step = 1200 / peaks.length
  const part = Math.min(1, Math.max(0, progress))
  const played = Math.round(part * peaks.length)
  const bars = (from: number, to: number) => peaks.slice(from, to)
    .map((peak, i) => `M${(from + i) * step} ${24 - peak * 22}v${peak * 44}`).join('')
  const cursor = `M${part * 1200} 0v48`
  return <svg className="wave" aria-hidden="true" viewBox="0 0 1200 48" preserveAspectRatio="none" strokeWidth={step * 0.6}>
    <path className="played" d={bars(0, played)} />
    <path className={mixing ? 'coming' : 'rest'} d={bars(played, peaks.length)} />
    <path className="gap" strokeWidth="8" d={cursor} /><path className="cursor" strokeWidth="3" d={cursor} />
  </svg>
}

function status({ state, mix }: Playback) {
  if (mix) return (state === 'paused' ? 'Troca em pausa' : 'Trocando') + ' · faltam ' +
    seconds(Math.max(0, Math.ceil(mix.total - mix.elapsed)))
  return { stopped: 'Tudo pronto para tocar', playing: 'Tocando agora', paused: 'Em pausa' }[state]
}

function Preparing({ playback, queue }: Pick<RoomState, 'playback' | 'queue'>) {
  const songs = playback ? 1 : 0
  return <div className="stack">
    <h2 className="title">Preparando {queue.filter(s => s.ready).length + songs} de {queue.length + songs} músicas…</h2>
    {/* Back to the approved text about the beat when the songs change in time with it (PR 6 of ADR 0010). */}
    <p>Estamos lendo os arquivos.{playback && ` ${playback.song.name} já pode tocar.`}</p>
  </div>
}

function Now({ playback, next }: { playback: Playback, next?: QueuedSong }) {
  const { state, song, mix } = playback
  const artists = [song.artist, mix?.to.artist].filter(Boolean).join(' → ')
  const speed = !mix && song.bpm ? Math.round(song.bpm) + ' batidas por minuto' : ''
  return <div className="row top">
    <div className="grow">
      <strong className={state === 'playing' ? 'ok' : 'soft'}>{status(playback)}</strong>
      <h2 className="display name">{mix ? song.name + ' → ' + mix.to.name : song.name}</h2>
      <span className="soft name">{[artists, speed].filter(Boolean).join(' · ')}</span>
    </div>
    <div><small>{mix ? 'Em andamento' : 'A seguir'}</small>
      <p className="title name">{mix ? longTransition(mix.transition)
        : next ? [next.name, next.artist].filter(Boolean).join(' · ') : 'Nada na fila ainda'}</p>
    </div>
  </div>
}

export function Player({ playback, queue, blocked, act }: Pick<RoomState, 'playback' | 'queue' | 'blocked'> & {
  act: (action: RoomAction) => void
}) {
  const started = playback && (playback.state !== 'stopped' || queue.every(s => s.ready)) ? playback : undefined
  const mix = started?.mix
  const waits = seekWaits({ playback: started, queue })
  const { point, end, bar } = useSeek(started, waits, act)
  const help = useId()
  // The buttons keep their place when the panel changes, so the focus stays on the one just pressed.
  return <section className="panel player stack" aria-label="Reprodução">
    {started ? <Now playback={started} next={queue[0]} /> : <Preparing playback={playback} queue={queue} />}
    {started && <div className="bar" {...bar} aria-describedby={waits ? help : undefined}>
      <Wave peaks={started.peaks} progress={end ? point / end : 0} mixing={!!mix} />
    </div>}
    <div className="row">
      {playback?.state === 'playing'
        ? <Action className="primary" onClick={() => act({ type: 'pause' })}><span aria-hidden="true">Ⅱ </span>Pausar</Action>
        : <Action className="primary" blocked={blocked.play} onClick={() => act({ type: 'play' })}>
          <span aria-hidden="true">▶ </span>Tocar</Action>}
      {started && <>
        <Action blocked={blocked.next} onClick={() => act({ type: 'next' })}>Próxima<span aria-hidden="true"> ›</span></Action>
        {/* The same length that is written in words above. */}
        <span className="number accent">{clock(point)}{end !== undefined && ' / ' + clock(mix?.transition.seconds ?? end)}</span>
        {waits && <small id={help}>Espere a troca terminar para avançar ou voltar.</small>}
      </>}
    </div>
  </section>
}
