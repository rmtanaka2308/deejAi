// Simplified from shadcn/ui, apps/v4/registry/bases/base/ui/dialog.tsx (MIT, see LICENSE).
import { Dialog as Primitive } from '@base-ui/react/dialog'
import type { KeyboardEvent, MouseEvent } from 'react'
import './theme.css'

export const Dialog = Primitive.Root

function keepKeys(event: KeyboardEvent) {
  // The key that opened the window may still be held, and now it would press the button that got the focus.
  if (event.key === 'Enter' && event.repeat) event.preventDefault()
  // The Sala hears the keys of the whole window, so Space here would pause the music behind.
  if (event.key !== 'Escape') event.stopPropagation()
}
// A click outside would leave the focus nowhere, and the next Space would go to the Sala.
const keepFocus = (event: MouseEvent) => event.preventDefault()

/** The middle of it scrolls (DialogBody), so what is above and below stays in sight. */
export function DialogContent(props: Primitive.Popup.Props) {
  return <Primitive.Portal data-slot="dialog-portal">
    <Primitive.Backdrop data-slot="dialog-overlay" onMouseDown={keepFocus} className={'fixed inset-0 z-50 bg-background/70 '
      + '[transition:opacity_var(--motion-fast)] data-starting-style:opacity-0'} />
    <Primitive.Popup data-slot="dialog-content" onKeyDown={keepKeys} className={'fixed inset-4 z-50 m-auto flex h-fit max-h-[calc(100dvh-2*var(--space-lg))] '
      + 'max-w-[74ch] flex-col overflow-hidden rounded-lg border border-input bg-popover font-sans text-base text-foreground outline-none '
      + '[transition:var(--motion-settle)] data-starting-style:translate-y-3 data-starting-style:opacity-0 '
      + 'narrow:inset-2 narrow:max-h-[calc(100dvh-2*var(--space-sm))]'} {...props} />
  </Primitive.Portal>
}

export function DialogTitle(props: Primitive.Title.Props) {
  return <Primitive.Title data-slot="dialog-title" className="flex min-w-0 flex-1 items-center gap-3 text-lg font-semibold" {...props} />
}
