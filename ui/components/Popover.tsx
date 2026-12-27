// Simplified from shadcn/ui, apps/v4/registry/bases/base/ui/popover.tsx (MIT, see LICENSE).
import { Popover as Primitive } from '@base-ui/react/popover'
import type { RefObject } from 'react'
import './theme.css'

export const Popover = Primitive.Root

/** Over the element in `anchor`, and never bigger than the room that the window has there. */
export function PopoverContent({ anchor, ...props }: Primitive.Popup.Props & { anchor: RefObject<HTMLElement | null> }) {
  return <Primitive.Portal data-slot="popover-portal">
    <Primitive.Positioner data-slot="popover-positioner" anchor={anchor} side="top" align="start" sideOffset={6} collisionPadding={8}
      collisionAvoidance={{ side: 'none', align: 'shift' }} className="z-50">
      <Primitive.Popup data-slot="popover-content" style={{ maxWidth: 'var(--available-width)', maxHeight: 'var(--available-height)' }}
        className={'flex flex-col overflow-hidden rounded-lg border border-input bg-popover font-sans text-base text-foreground outline-none '
          + '[transition:var(--motion-fast)] data-[starting-style]:translate-y-1 '
          + 'data-[starting-style]:opacity-0 data-[ending-style]:opacity-0'} {...props} />
    </Primitive.Positioner>
  </Primitive.Portal>
}
