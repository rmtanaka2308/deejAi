// Simplified from shadcn/ui, apps/v4/registry/bases/base/ui/button.tsx (MIT, see LICENSE).
import type { ComponentProps } from 'react'
import './theme.css'

const variants = {
  default: 'border-primary bg-primary text-primary-foreground',
  outline: 'border-input bg-secondary text-foreground hover:border-primary',
}

export function Button({ variant = 'default', ...props }: ComponentProps<'button'> & { variant?: keyof typeof variants }) {
  return <button type="button" data-slot="button" className={'min-h-control cursor-pointer rounded-sm border px-3 py-1 '
    + 'font-semibold [transition:border-color_var(--motion-fast)] ' + variants[variant]} {...props} />
}
