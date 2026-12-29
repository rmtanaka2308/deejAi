// Interactive acceptance tests for #554 in a real page: opening/closing bridge details with keyboard,
// picking Mashup in the editor to call makeMashup, and replacing an active bridge with a common transition.
import { flushSync } from 'react-dom'
import { scenes } from '../room/scenes'
import type { QueuedSong, RoomState } from '../room/state'
import { button, motion, open, pass, type Expect } from './openRoom'
import { enter, focusOn, press } from './testScreen'

const { playing, editing } = scenes
const [brisa, lume, pulso] = playing.state.queue
const bridgeSong: QueuedSong = {
  id: 'm1',
  name: 'Voz de Brisa com a base de Lume',
  seconds: 20,
  ready: true,
  transitionBlocked: 'O mashup liga as duas músicas sem troca.',
  bridge: { voice: 'Brisa', base: 'Lume' },
}
const bridgedState: RoomState = {
  ...playing.state,
  suggestion: undefined,
  queue: [
    brisa,
    bridgeSong,
    { ...lume, transition: undefined, transitionBlocked: 'O mashup liga as duas músicas sem troca.' },
    pulso,
  ],
}

export async function testMashupBridge(expect: Expect) {
  motion(false)

  // 1. Bridge detail: closed exposes no focusable/readable "Tirar mashup"; open shows voice, base, and remove; Esc closes.
  {
    const screen = open(bridgedState)
    await pass(20)
    const trigger = [...screen.place.querySelectorAll<HTMLElement>('button')]
      .find(b => /Mashup.*Brisa.*Lume/i.test(b.ariaLabel ?? b.textContent ?? ''))
    expect(!!trigger, 'a button represents the mashup link between Brisa and Lume', 'none')
    expect(!button(screen.place, 'Tirar mashup'), 'while closed, "Tirar mashup" is not in the tab order or screen', 'present')
    if (trigger) {
      enter(trigger)
      flushSync(() => trigger.click())
      await pass(20)
      expect(trigger.getAttribute('aria-expanded') === 'true', 'clicking opens the bridge detail', trigger.getAttribute('aria-expanded'))
      const remove = button(screen.place, 'Tirar mashup')
      expect(!!remove && remove.checkVisibility(), 'once opened, "Tirar mashup" is visible and focusable', remove?.outerHTML ?? 'none')
      const region = remove?.closest<HTMLElement>('[role="region"], [role="dialog"], .bridge-card, .bridge-detail') ?? screen.place
      expect(/Voz.*Brisa/i.test(region.textContent ?? '') && /Base.*Lume/i.test(region.textContent ?? ''),
        'opened detail names voice and base', region.textContent)
      if (remove) {
        focusOn(remove)
        expect(document.activeElement === remove, '"Tirar mashup" receives focus when opened', document.activeElement?.tagName)
        press('Escape')
        await pass(20)
        expect(trigger.getAttribute('aria-expanded') === 'false', 'Esc closes the bridge detail', trigger.getAttribute('aria-expanded'))
        expect(document.activeElement === trigger, 'Esc returns focus to the bridge button', document.activeElement?.ariaLabel)

        flushSync(() => trigger.click())
        await pass(20)
        const again = button(screen.place, 'Tirar mashup')
        screen.asked()
        again?.click()
        await pass(20)
        expect(JSON.stringify(screen.asked()) === JSON.stringify([{ type: 'removeSong', songId: 'm1' }]),
          'clicking "Tirar mashup" removes the bridge song', screen.asked())
      }
    }
    screen.close()
  }

  // 2. Editor: choosing Mashup and clicking Aplicar calls makeMashup with voice and base.
  {
    const screen = open({
      ...editing.state,
      editor: { ...editing.state.editor, suggestion: undefined, mashup: { voiceId: 'mare', reason: 'Mesmo ritmo e tom.' } },
    })
    await pass(20)
    const mashupRadio = [...screen.place.querySelectorAll<HTMLElement>('.editor button[role="radio"]')]
      .find(b => b.ariaLabel === 'Mashup')
    expect(!!mashupRadio, 'editor offers Mashup radio choice', 'none')
    if (mashupRadio) {
      flushSync(() => mashupRadio.click())
      await pass(20)
      screen.asked()
      button(screen.place.querySelector('.editor')!, 'Aplicar')?.click()
      await pass(20)
      expect(JSON.stringify(screen.asked()) === JSON.stringify([{ type: 'makeMashup', voiceId: 'mare', baseId: 'brisa' }]),
        'picking Mashup and clicking Aplicar calls makeMashup', screen.asked())
    }
    screen.close()
  }

  // 3. Editor with active bridge: choosing a regular transition and clicking Aplicar calls applyTransition.
  {
    const screen = open({
      ...editing.state,
      editor: { ...editing.state.editor, suggestion: undefined, mashup: { voiceId: 'mare', bridgeId: 'm0' } },
    })
    await pass(20)
    const radios = [...screen.place.querySelectorAll<HTMLElement>('.editor button[role="radio"]')]
    const mashupRadio = radios.find(b => b.ariaLabel === 'Mashup')
    const bassRadio = radios.find(b => b.ariaLabel === 'Troca de graves')
    expect(mashupRadio?.getAttribute('aria-checked') === 'true', 'with active bridge, Mashup starts checked', mashupRadio?.getAttribute('aria-checked'))
    if (bassRadio) {
      flushSync(() => bassRadio.click())
      await pass(20)
      screen.asked()
      button(screen.place.querySelector('.editor')!, 'Aplicar')?.click()
      await pass(20)
      expect(JSON.stringify(screen.asked()) === JSON.stringify([
        { type: 'applyTransition', songId: 'brisa', transition: { type: 'bassSwap', beats: 16 } },
      ]), 'switching from active bridge to Troca de graves calls applyTransition', screen.asked())
    }
    screen.close()
  }

  motion()
}
