import type { LucideIcon } from 'lucide-react'
import type { ComponentProps } from 'react'
import { Action } from './Action'

type Props = ComponentProps<typeof Action> & {
  icon: LucideIcon
  /** What a screen reader calls it. */
  name: string
  /** What the screen shows, when the name says more than a person has to read. */
  tip?: string
}

/**
 * A button with a picture and no written words. The mouse and the keys show its name, or why it cannot be used now
 * (Tip.tsx). `children` go over the picture.
 */
export function IconButton({ icon: Icon, name, tip = name, blocked, children, ...props }: Props) {
  return <Action className="icon" aria-label={name} data-tip={blocked ?? tip} blocked={blocked} quiet {...props}>
    <Icon />{children}</Action>
}
