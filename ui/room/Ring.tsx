import type { QueuedSong } from './state'

/** How much of a song was read: empty while it waits, then it fills, or turns when nobody knows how much is left. */
export function Ring({ reading }: Pick<QueuedSong, 'reading'>) {
  const percent = reading?.progress === undefined ? undefined : Math.round(reading.progress * 100)
  const known = percent !== undefined
  return <svg className={reading && !known ? 'ring turning' : 'ring'} role="img" viewBox="0 0 24 24" strokeWidth="3"
    aria-label={known ? `Preparando, ${percent}%` : 'Preparando'}>
    {/* Darker while it is read, so the green stands out. */}
    <circle className={reading ? 'unread' : 'rest'} cx="12" cy="12" r="9" />
    {/* From the top. Three loose pieces do not look like a part already read, even when they do not turn. */}
    {reading && <circle className="read" cx="12" cy="12" r="9" transform="rotate(-90 12 12)" pathLength="100"
      strokeDasharray={known ? percent + ' 100' : '11 22.33'} />}
  </svg>
}
