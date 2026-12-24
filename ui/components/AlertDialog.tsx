// Simplified from shadcn/ui, apps/v4/registry/bases/base/ui/alert-dialog.tsx (MIT, see LICENSE).
import { AlertDialog as Primitive } from '@base-ui/react/alert-dialog'
import type { ComponentProps, KeyboardEvent, MouseEvent } from 'react'
import { Button } from './Button'
import './theme.css'

export const AlertDialog = Primitive.Root

// The Sala hears the keys of the whole window, so Space or Ctrl+Z here would reach the music behind. Esc closes the dialog.
function keepKeys(event: KeyboardEvent) {
  if (event.key !== 'Escape') event.stopPropagation()
}
// A click outside would leave the focus nowhere, and the next Space would go to the Sala.
const keepFocus = (event: MouseEvent) => event.preventDefault()

export function AlertDialogContent(props: Primitive.Popup.Props) {
  return <Primitive.Portal data-slot="alert-dialog-portal">
    <Primitive.Backdrop data-slot="alert-dialog-overlay" className="fixed inset-0 z-50 bg-background/70" onMouseDown={keepFocus} />
    <Primitive.Popup data-slot="alert-dialog-content" onKeyDown={keepKeys} className={'fixed inset-4 z-50 m-auto grid h-fit '
      + 'max-w-[52ch] gap-4 rounded-lg border border-input bg-popover p-6 font-sans text-base text-foreground outline-none'} {...props} />
  </Primitive.Portal>
}

export function AlertDialogTitle(props: Primitive.Title.Props) {
  return <Primitive.Title data-slot="alert-dialog-title" className="text-lg font-semibold" {...props} />
}

export function AlertDialogDescription(props: Primitive.Description.Props) {
  return <Primitive.Description data-slot="alert-dialog-description" className="text-muted-foreground" {...props} />
}

export function AlertDialogFooter(props: ComponentProps<'div'>) {
  return <div data-slot="alert-dialog-footer" className="flex flex-wrap justify-end gap-2" {...props} />
}

/** Closes the dialog, like Esc. */
export function AlertDialogCancel(props: Primitive.Close.Props) {
  return <Primitive.Close data-slot="alert-dialog-cancel" render={<Button variant="outline" />} {...props} />
}
