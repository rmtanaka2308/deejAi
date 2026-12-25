import { useEffect, useLayoutEffect, useRef, useState } from 'react'
import type { RoomAction, RoomState } from './state'

/** How long the first press waits for a second one, in ms. */
const wait = 250
/** Until then, in ms, a press is still part of the same double click. It is the usual time of the system. */
const doubleClick = 500

/** What a button plays. Without `songId`, it is Próxima. `waiting` tells the button when it starts and stops waiting. */
export type SongPress = { songId?: string, waiting: (on: boolean) => void }

/** Whether the button of `songId` can still change songs. */
function free({ blocked, queue }: RoomState, songId?: string) {
  if (songId === undefined) return !blocked.next
  const song = queue.find(s => s.id === songId)
  return !!song && !song.playBlocked
}

/**
 * One press cuts to a song, and two quick ones ask for a transition. All the buttons share the wait: after a cut the
 * list moves up, and a late second press would fall on another song. Always returns the same function, or every row
 * would be drawn again.
 */
export function useSongChange(state: RoomState, act: (action: RoomAction) => void, say: (text: string) => void) {
  const latest = useRef({ state, act, say })
  useLayoutEffect(() => { latest.current = { state, act, say } })

  const [{ press, stop }] = useState(() => {
    let first: SongPress | undefined
    /** The songs just changed, so what comes now is the rest of the same double click. */
    let resting = false
    let timer: ReturnType<typeof setTimeout> | undefined

    function stop() {
      clearTimeout(timer)
      first?.waiting(false)
      first = undefined
      resting = false
    }
    function rest(ms: number) {
      resting = true
      timer = setTimeout(stop, ms)
    }
    function ask(songId: string | undefined, change: 'cut' | 'transition') {
      const { state, act, say } = latest.current
      // Something may have changed during the wait.
      if (!free(state, songId)) return
      act(songId === undefined ? { type: 'next', change } : { type: 'playSong', songId, change })
      const song = songId === undefined ? state.queue[0] : state.queue.find(s => s.id === songId)
      // A cut is heard at once, and so is any change before the first song plays.
      if (change === 'transition' && song && state.playback?.state !== 'stopped') say(`Transição para ${song.name} a caminho.`)
    }
    function press(next: SongPress) {
      if (resting) return
      const { songId } = next
      const second = first && first.songId === songId
      stop()
      if (second) {
        rest(doubleClick)
        return ask(songId, 'transition')
      }
      first = next
      next.waiting(true)
      timer = setTimeout(() => {
        stop()
        rest(doubleClick - wait)
        ask(songId, 'cut')
      }, wait)
    }
    return { press, stop }
  })
  useEffect(() => stop, [stop])
  return press
}
