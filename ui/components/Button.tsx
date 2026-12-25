// Simplified from shadcn/ui, apps/v4/registry/bases/base/ui/button.tsx (MIT, see LICENSE).
import type { ComponentProps } from 'react'
import './theme.css'

const variants = {
  default: 'border-primary bg-primary text-primary-foreground',
  outline: 'border-input bg-secondary text-foreground hover:border-primary',
  ghost: 'border-popover text-foreground hover:border-primary hover:bg-secondary',
  cli: 'border-cli-accent bg-cli-accent text-primary-foreground',
  cliOutline: 'border-cli-line bg-cli-surface text-foreground hover:border-cli-accent',
  cliGhost: 'border-cli text-foreground hover:border-cli-line hover:bg-cli-surface',
}
const sizes = { default: 'px-3 py-1', icon: 'w-control' }

type Props = ComponentProps<'button'> & { variant?: keyof typeof variants, size?: keyof typeof sizes }

export function Button({ variant = 'default', size = 'default', ...props }: Props) {
  return <button type="button" data-slot="button" className={'inline-flex min-h-control shrink-0 cursor-pointer items-center '
    + 'justify-center gap-2 rounded-sm border font-semibold [transition:border-color_var(--motion-fast)] [&_svg]:size-4 '
    + 'aria-disabled:cursor-not-allowed aria-disabled:border-cli-line aria-disabled:bg-cli aria-disabled:text-cli-muted '
    + variants[variant] + ' ' + sizes[size]} {...props} />
}
