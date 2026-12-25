import { useState, type ComponentProps } from 'react'
import { IconButton } from './IconButton'
import type { SongPress } from './useSongChange'

type Props = Omit<ComponentProps<typeof IconButton>, 'onClick' | 'onKeyDown'> & {
  /** The song it plays. Without it, the next one. */
  songId?: string
  change: (press: SongPress) => void
  /** The change to its song is about to start. */
  coming?: boolean
}

/** A button that changes songs: one press cuts, and two quick ones make a transition (useSongChange.ts). */
export function ChangeButton({ songId, change, coming, name, tip = name, className = '', ...props }: Props) {
  // Here and not in the queue, so waiting draws no row again.
  const [waiting, setWaiting] = useState(false)
  const look = waiting ? ' waiting' : coming ? ' coming' : ''
  const ways = '. Duas vezes, com transição.'
  return <IconButton {...props} name={name + ways} tip={tip + ways} className={`icon ${className}${look}`}
    onClick={() => change({ songId, waiting: setWaiting })}
    // The browser clicks again and again while Enter is held.
    onKeyDown={event => { if (event.repeat && event.key === 'Enter') event.preventDefault() }} />
}
