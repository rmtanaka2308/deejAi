import { useId, type ComponentProps } from 'react'

type Props = ComponentProps<'button'> & {
  /** Why it cannot happen now. */
  blocked?: string
  /** The id of a reason already on the screen, when several buttons share it. */
  reasonId?: string
  /** The reason is only for who hears the screen, because a `data-tip` already shows it to who sees it. */
  quiet?: boolean
}

/**
 * A button that explains itself when it cannot be used. It stays in the Tab order while blocked,
 * so the reason can be found by keyboard and the focus is not lost when it becomes blocked.
 */
export function Action({ blocked, reasonId, quiet, onClick, ...props }: Props) {
  const own = useId()
  return <>
    <button type="button" {...props} aria-disabled={blocked ? true : undefined}
      aria-describedby={blocked ? reasonId ?? own : props['aria-describedby']} onClick={blocked ? undefined : onClick} />
    {blocked && !reasonId && <small className={quiet ? 'spoken' : undefined} id={own}>{blocked}</small>}
  </>
}
