import { memo, useId } from 'react'
import type { Song } from './state'
import { clock } from './texts'

const Row = memo(function Row({ song: { name, artist, seconds } }: { song: Song }) {
  return <li className="row line">
    <div className="grow name"><strong>{name}</strong>{artist && ' · ' + artist}</div>
    {seconds !== undefined && <span className="number">{clock(seconds)}</span>}
  </li>
})

/** The songs that already played, below the queue and in the same scroll. They are only to read: nothing here can be pressed. */
export const Played = memo(function Played({ songs }: { songs: Song[] }) {
  const title = useId()
  return <section className="past" aria-labelledby={title}>
    <h3 id={title} className="row soft">Já tocaram</h3>
    <ol>{songs.map(song => <Row key={song.id} song={song} />)}</ol>
  </section>
})
