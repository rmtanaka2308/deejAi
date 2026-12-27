import { useLayoutEffect, useRef, type SyntheticEvent } from 'react'

/** Most buttons leave when they are used. With the focus on nothing, the next Space would pause the music. */
export function useKeptFocus(enter: () => void) {
  const focused = useRef<Element>(null)
  useLayoutEffect(() => {
    if (!focused.current || focused.current.isConnected) return
    focused.current = null
    enter()
  })
  const keep = (_: SyntheticEvent) => { focused.current = document.activeElement }
  return { onFocus: keep, onClick: keep, onBlur() { focused.current = null } }
}
