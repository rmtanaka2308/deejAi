// Simplified from shadcn/ui, apps/v4/registry/bases/base/ui/native-select.tsx (MIT, see LICENSE).
import type { ComponentProps } from 'react'
import './theme.css'

const variants = {
  default: 'border-input bg-secondary hover:border-primary',
  cli: 'border-cli-line bg-cli hover:border-cli-accent',
}

type Props = ComponentProps<'select'> & { variant?: keyof typeof variants }

export function NativeSelect({ variant = 'default', ...props }: Props) {
  return <select data-slot="native-select" className={'min-h-control cursor-pointer rounded-sm border px-3 py-1 '
    + 'text-foreground ' + variants[variant]} {...props} />
}
