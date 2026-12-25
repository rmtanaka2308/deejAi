import type { LucideIcon } from 'lucide-react'
import { useId, type ComponentProps } from 'react'
import { Button } from './Button'
import { Tooltip } from './Tooltip'

type Props = ComponentProps<typeof Button> & {
  icon: LucideIcon
  name: string
  /** Why it cannot be used now. It stays in the Tab order, so the reason can be found and the focus is not lost. */
  blocked?: string
}

/** A button with only a picture. The mouse and the keys show its name, or why it cannot be used now. */
export function IconButton({ icon: Icon, name, blocked, onClick, ...props }: Props) {
  const reason = useId()
  return <>
    <Tooltip text={blocked ?? name} stays={!!blocked}>
      <Button variant="ghost" size="icon" aria-label={name} aria-disabled={blocked ? true : undefined}
        aria-describedby={blocked && reason} onClick={blocked ? undefined : onClick} {...props}><Icon /></Button>
    </Tooltip>
    {blocked && <span hidden id={reason}>{blocked}</span>}
  </>
}
