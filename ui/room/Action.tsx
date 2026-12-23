import { useId, type ComponentProps } from 'react'

type Props = ComponentProps<'button'> & {
  /** Why it cannot happen now. */
  blocked?: string
  /** The id of a reason already on the screen, when several buttons share it. */
  reasonId?: string
}

/**
 * A button that explains itself when it cannot be used. It stays in the Tab order while blocked,
 * so the reason can be found by keyboard and the focus is not lost when it becomes blocked.
 */
export function Action({ blocked, reasonId, onClick, ...props }: Props) {
  const own = useId()
  return <>
    <button type="button" {...props} aria-disabled={blocked ? true : undefined}
      aria-describedby={blocked ? reasonId ?? own : props['aria-describedby']} onClick={blocked ? undefined : onClick} />
    {blocked && !reasonId && <small id={own}>{blocked}</small>}
  </>
}
