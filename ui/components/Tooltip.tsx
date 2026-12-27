// Simplified from shadcn/ui, apps/v4/registry/bases/base/ui/tooltip.tsx (MIT, see LICENSE).
import { Tooltip as Primitive } from '@base-ui/react/tooltip'
import type { ReactElement } from 'react'
import './theme.css'

/** Shows `text`, if any, when the mouse rests on the button in `children`, or when the keys arrive at it. The Sala has its own (Tip.tsx). */
export function Tooltip({ text, stays, side = 'top', children }: { text?: string, stays?: boolean, side?: 'top' | 'left' | 'right', children: ReactElement }) {
  return <Primitive.Root disabled={!text}>
    <Primitive.Trigger data-slot="tooltip-trigger" delay={250} closeOnClick={!stays} render={children} />
    <Primitive.Portal data-slot="tooltip-portal">
      <Primitive.Positioner data-slot="tooltip-positioner" side={side} sideOffset={6} collisionPadding={6} className="z-50">
        <Primitive.Popup data-slot="tooltip-content" className={'max-w-[48ch] rounded-sm bg-foreground px-2 py-1 text-center '
          + 'font-sans text-sm font-semibold text-primary-foreground'}>{text}</Primitive.Popup>
      </Primitive.Positioner>
    </Primitive.Portal>
  </Primitive.Root>
}
