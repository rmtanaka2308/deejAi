// Simplified from shadcn/ui, apps/v4/registry/bases/base/ui/textarea.tsx (MIT, see LICENSE).
import type { ComponentProps } from 'react'
import './theme.css'

const variants = {
  default: 'rounded-sm border border-input bg-background px-3 py-1 placeholder:text-muted-foreground hover:border-primary',
  cli: 'border-0 bg-cli px-1 py-1 text-foreground placeholder:text-cli-muted',
}

type Props = ComponentProps<'textarea'> & { variant?: keyof typeof variants }

/** It starts with one line and gets taller with the text, up to four. */
export function Textarea({ variant = 'default', ...props }: Props) {
  return <textarea data-slot="textarea" rows={1} className={'field-sizing-content max-h-[5lh] min-h-control w-full min-w-0 resize-none '
    + 'wrap-anywhere ' + variants[variant]} {...props} />
}
