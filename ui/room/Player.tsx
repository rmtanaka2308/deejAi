import { useEffect, useId, useRef, type ComponentProps } from 'react'
import { Action } from './Action'
import { createBars, type Scene } from './bars'
import { seekWaits } from './rules'
import { clock, longTransition, seconds } from './texts'
import type { Playback, RoomAction, RoomState } from './state'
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
    <p className="spoken">Estamos lendo os arquivos.{playback && ` ${playback.song.name} já pode tocar.`}</p>
  </>
}

/** What is playing. The screen shows little, and what it only hints at is written for who hears it. */
function Now({ playback, color }: { playback: Playback, color: ReturnType<typeof songColors> }) {
  const { song, mix } = playback
  const artists = [song.artist, mix?.to.artist].filter(Boolean).join(' → ')
  const speed = !mix && song.bpm ? Math.round(song.bpm) + ' BPM' : ''
  return <>
    <p className="spoken">{status(playback)}</p>
    <h2 className="display name">{mix ? <><span style={{ color: color(song) }}>{song.name}</span> <small>→</small>{' '}
      <span style={{ color: color(mix.to) }}>{mix.to.name}</span></> : song.name}</h2>
    <span className="soft name">{[artists, speed].filter(Boolean).join(' · ')}</span>
    {mix && <p className="spoken">{longTransition(mix.transition)}</p>}
  </>
}

/** The sound of the songs behind the words. The drawing asks for the levels by itself, so nothing else changes in the page. */
function Bars(scene: Scene) {
  const canvas = useRef<HTMLCanvasElement>(null), bars = useRef<ReturnType<typeof createBars>>(undefined)
  useEffect(() => {
    const made = bars.current = createBars(canvas.current!)
    return () => made.stop()
  }, [])
  useEffect(() => bars.current!.show(scene))
  return <canvas ref={canvas} aria-hidden="true" />
}

const icons = {
  play: 'M7 3.9c0-.9 1-1.5 1.8-1l12 7.9c.8.5.8 1.7 0 2.3l-12 7.9c-.8.5-1.8-.1-1.8-1z',
  pause: 'M5.5 3.5h4.5v17H5.5zM14 3.5h4.5v17H14z',
  back: 'M5 4.5h2.6v6.1L18 4.3c.7-.4 1.5 0 1.5.8v13.8c0 .8-.8 1.2-1.5.8L7.6 13.4v6.1H5z',
  next: 'M19 4.5h-2.6v6.1L6 4.3c-.7-.4-1.5 0-1.5.8v13.8c0 .8.8 1.2 1.5.8l10.4-6.3v6.1H19z',
}

/** A button with only a drawing. The pointer and the focus show its name, or why it cannot be used now. */
function IconAction({ name, icon, blocked, ...props }: ComponentProps<typeof Action> & { name: string, icon: keyof typeof icons }) {
  return <Action className="icon" aria-label={name} data-tip={blocked ?? name} blocked={blocked} quiet {...props}>
    <svg viewBox="0 0 24 24" aria-hidden="true"><path d={icons[icon]} /></svg></Action>
}

export function Player({ playback, queue, blocked, levels, act }: Pick<RoomState, 'playback' | 'queue' | 'blocked'> & {
  levels?: Scene['levels'], act: (action: RoomAction) => void
}) {
  const started = playback && (playback.state !== 'stopped' || queue.every(s => s.ready)) ? playback : undefined
  const mix = started?.mix, next = queue[0]
  const waits = seekWaits({ playback: started, queue }) ? 'Espere a troca terminar para avançar ou voltar.' : undefined
  const { point, end, bar } = useSeek(started, !!waits, act)
  const [help, whyPlay] = [useId(), useId()]
  const color = songColors([playback?.song, playback?.mix?.to, ...queue].filter(song => !!song))
  const [verb, action] = playback?.state === 'playing' ? ['Pausar', 'pause'] as const : ['Tocar', 'play'] as const
  const cannotPlay = action === 'play' ? blocked.play : undefined
  const sound = ({ id }: { id: string }) => ({ id, color: color({ id }) })
  return <section className="panel player" aria-label="Reprodução">
    {started && levels && <Bars levels={levels} playing={started.state === 'playing'}
      song={sound(started.song)} next={mix && sound(mix.to)} part={end ? Math.min(1, point / end) : 0} />}
    <div className="now">
      {started ? <Now playback={started} color={color} /> : <Preparing playback={playback} queue={queue} />}
      {cannotPlay && <small className="below" id={whyPlay}>{cannotPlay}</small>}
    </div>
    {/* The big one stays in the middle, also when it is alone. */}
    <div className="controls">
      {/* The song before this one comes with #211. */}
      {started && <IconAction name="Voltar ao começo" icon="back" reasonId={waits && help}
        blocked={waits ?? (started.state === 'stopped' ? 'Toque a música para poder voltar ao começo.' : undefined)}
        onClick={() => act({ type: 'seek', songId: started.song.id, seconds: 0 })} />}
      <IconAction name={verb} icon={action} className="primary round" blocked={cannotPlay} reasonId={whyPlay}
        onClick={() => act({ type: action })} />
      {started && <IconAction name="Próxima" icon="next" blocked={blocked.next} onClick={() => act({ type: 'next' })} />}
    </div>
    {started && !mix && <div className="next">
      <small>A seguir</small>
      <p className="title name">{next ? [next.name, next.artist].filter(Boolean).join(' · ') : 'Nada na fila ainda'}</p>
    </div>}
    {started && <div className="progress">
      <span className="number">{clock(point)}</span>
      {/* In a change, the color of the song that comes in takes the place of the other. */}
      <div className={mix ? 'bar mixing' : 'bar'} style={{ color: color(started.song) }} {...bar} data-tip={waits}
        aria-describedby={waits && help}>
        {!!end && <i style={{ width: Math.min(1, point / end) * 100 + '%', color: mix && color(mix.to) }} />}
      </div>
      {/* The length that who hears the screen gets in words. */}
      {end !== undefined && <span className="number">{clock(mix?.transition.seconds ?? end)}</span>}
      {waits && <span className="spoken" id={help}>{waits}</span>}
    </div>}
  </section>
}
