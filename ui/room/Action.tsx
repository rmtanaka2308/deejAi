import { useId, type ComponentProps } from 'react'

type Props = ComponentProps<'button'> & {
  /** Why it cannot happen now. */
  blocked?: string
  /** The id of a reason already on the screen, when several buttons share it. */
  reasonId?: string
  /** The reason is not written here, because a `data-tip` shows it (Tip.tsx). A screen reader still finds it by its id. */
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
    {blocked && !reasonId && <small hidden={quiet} id={own}>{blocked}</small>}
  </>
}
