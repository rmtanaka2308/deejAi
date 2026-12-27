import { ListPlus } from 'lucide-react'
import { memo, useId, type PointerEvent, type ReactNode } from 'react'
import { IconButton } from './IconButton'
import type { PlayedSong } from './state'
import { clock } from './texts'

type Press = (event: PointerEvent, song: PlayedSong) => void

/** What a card says. The song in the hand has `children` below its name. */
export function Card({ song: { name, artist, seconds }, children }: { song: PlayedSong, children?: ReactNode }) {
  return <>
    <div className="grow name"><strong>{name}</strong>{artist && ' · ' + artist}{children}</div>
    {seconds !== undefined && <span className="number">{clock(seconds)}</span>}
  </>
}

const Row = memo(function Row({ song, press, requeue }: { song: PlayedSong, press: Press, requeue: (songId: string) => void }) {
  const { id, name, blocked } = song
  return <li className={blocked ? 'row line' : 'row line loose'} onPointerDown={event => { if (!blocked) press(event, song) }}>
    <Card song={song} />
    <IconButton icon={ListPlus} name={`Colocar ${name} na fila de novo`} tip="Colocar na fila de novo" blocked={blocked}
      data-requeue={id} onClick={() => requeue(id)} />
  </li>
})

/** The songs that already played, below the queue and in the same scroll. Each one can go back to the queue. */
export const Played = memo(function Played({ songs, ending, press, requeue }: {
  songs: PlayedSong[]
  /** A song would be left on the line, at the end of the queue. */
  ending: boolean
  press: Press
  requeue: (songId: string) => void
}) {
  const title = useId()
  return <section className={ending ? 'past ending' : 'past'} aria-labelledby={title}>
    <h3 id={title} className="row soft">Já tocaram</h3>
    <ol>{songs.map(song => <Row key={song.id} song={song} press={press} requeue={requeue} />)}</ol>
  </section>
})
