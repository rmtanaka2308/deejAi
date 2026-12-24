import { useId } from 'react'
import { Action } from './Action'
import { seekWaits } from './rules'
import { clock, longTransition, seconds } from './texts'
import type { Playback, QueuedSong, RoomAction, RoomState } from './state'
import { songColors } from './songColors'
import { useSeek } from './useSeek'

function status({ state, mix }: Playback) {
  if (mix) return (state === 'paused' ? 'Troca em pausa' : 'Trocando') + ' · faltam ' +
    seconds(Math.max(0, Math.ceil(mix.total - mix.elapsed)))
  return { stopped: 'Tudo pronto para tocar', playing: 'Tocando agora', paused: 'Em pausa' }[state]
}

function Preparing({ playback, queue }: Pick<RoomState, 'playback' | 'queue'>) {
  const songs = playback ? 1 : 0
  return <>
    <h2 className="title">Preparando {queue.filter(s => s.ready).length + songs} de {queue.length + songs} músicas…</h2>
    {/* Back to the approved text about the beat when the songs change in time with it (PR 6 of ADR 0010). */}
    <p>Estamos lendo os arquivos.{playback && ` ${playback.song.name} já pode tocar.`}</p>
  </>
}

/** What is playing. In a change, each name has the color of its song. */
function Now({ playback, color }: { playback: Playback, color: ReturnType<typeof songColors> }) {
  const { state, song, mix } = playback
  const artists = [song.artist, mix?.to.artist].filter(Boolean).join(' → ')
  const speed = !mix && song.bpm ? Math.round(song.bpm) + ' batidas por minuto' : ''
  return <>
    <strong className={state === 'playing' ? 'ok' : 'soft'}>{status(playback)}</strong>
    <h2 className="display name">{mix ? <><span style={{ color: color(song) }}>{song.name}</span> <small>→</small>{' '}
      <span style={{ color: color(mix.to) }}>{mix.to.name}</span></> : song.name}</h2>
    <span className="soft name">{[artists, speed].filter(Boolean).join(' · ')}</span>
  </>
}

const icons = {
  play: 'M7 3.9c0-.9 1-1.5 1.8-1l12 7.9c.8.5.8 1.7 0 2.3l-12 7.9c-.8.5-1.8-.1-1.8-1z',
  pause: 'M5.5 3.5h4.5v17H5.5zM14 3.5h4.5v17H14z',
  next: 'M19 4.5h-2.6v6.1L6 4.3c-.7-.4-1.5 0-1.5.8v13.8c0 .8.8 1.2 1.5.8l10.4-6.3v6.1H19z',
}
const Icon = ({ name }: { name: keyof typeof icons }) => <svg viewBox="0 0 24 24" aria-hidden="true"><path d={icons[name]} /></svg>

export function Player({ playback, queue, blocked, act }: Pick<RoomState, 'playback' | 'queue' | 'blocked'> & {
  act: (action: RoomAction) => void
}) {
  const started = playback && (playback.state !== 'stopped' || queue.every(s => s.ready)) ? playback : undefined
  const mix = started?.mix, next = queue[0]
  const waits = seekWaits({ playback: started, queue })
  const { point, end, bar } = useSeek(started, waits, act)
  const [help, whyPlay, whyNext] = [useId(), useId(), useId()]
  const color = songColors([playback?.song, playback?.mix?.to, ...queue].filter(song => !!song))
  const [verb, action] = playback?.state === 'playing' ? ['Pausar', 'pause'] as const : ['Tocar', 'play'] as const
  const cannotPlay = action === 'play' ? blocked.play : undefined
  return <section className="panel player" aria-label="Reprodução">
    <div className="now">
      {started ? <Now playback={started} color={color} /> : <Preparing playback={playback} queue={queue} />}
      {cannotPlay && <small className="below" id={whyPlay}>{cannotPlay}</small>}
    </div>
    {/* Pausar stays in the middle. The empty place on its left is for Aleatório (#210) and Anterior (#211). */}
    <div className="controls">
      <Action className="primary round" title={verb} blocked={cannotPlay} reasonId={whyPlay} onClick={() => act({ type: action })}>
        <Icon name={action} /><span className="spoken">{verb}</span></Action>
      {started && <Action className="bare" blocked={blocked.next} reasonId={whyNext} onClick={() => act({ type: 'next' })}>
        <Icon name="next" />Próxima</Action>}
    </div>
    {started && <div className="next">
      {/* The reasons come and go with each change, so they take the place that is empty beside the song. */}
      <small>{mix ? 'Em andamento' : 'A seguir'}{blocked.next && <> · <span id={whyNext}>{blocked.next}</span></>}</small>
      <p className="title name">{mix ? longTransition(mix.transition)
        : next ? [next.name, next.artist].filter(Boolean).join(' · ') : 'Nada na fila ainda'}</p>
      {waits && <small id={help}>Espere a troca terminar para avançar ou voltar.</small>}
    </div>}
    {started && <div className="progress">
      <span className="number">{clock(point)}</span>
      {/* In a change, the color of the song that comes in takes the place of the other. */}
      <div className={mix ? 'bar mixing' : 'bar'} style={{ color: color(started.song) }} {...bar} aria-describedby={waits ? help : undefined}>
        {!!end && <i style={{ width: Math.min(1, point / end) * 100 + '%', color: mix && color(mix.to) }} />}
      </div>
      {/* The same length that is written in words above. */}
      {end !== undefined && <span className="number">{clock(mix?.transition.seconds ?? end)}</span>}
    </div>}
  </section>
}
