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
    // The always-visible × has a longer accessible name beginning with the same words.
    const detailRemoval = () => [...screen.place.querySelectorAll('button')]
      .find(b => (b.ariaLabel ?? b.textContent?.trim()) === 'Tirar mashup')
    expect(!detailRemoval(), 'while closed, "Tirar mashup" is not in the tab order or screen', 'present')
    const unlink = button(screen.place, 'Tirar mashup entre Brisa e Lume')
    expect(!!unlink && unlink.checkVisibility(), 'a direct × button beside the mashup link unlinks it', unlink?.outerHTML ?? 'none')
    if (unlink) {
      screen.asked()
      unlink.click()
      await pass(20)
      expect(JSON.stringify(screen.asked()) === JSON.stringify([{ type: 'removeSong', songId: 'm1' }]),
        'clicking × removes the bridge song directly', screen.asked())
    }
    if (trigger) {
      enter(trigger)
      flushSync(() => trigger.click())
      await pass(20)
      expect(trigger.getAttribute('aria-expanded') === 'true', 'clicking opens the bridge detail', trigger.getAttribute('aria-expanded'))
      const remove = detailRemoval()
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
        const again = detailRemoval()
        screen.asked()
        again?.click()
        await pass(20)
        expect(JSON.stringify(screen.asked()) === JSON.stringify([{ type: 'removeSong', songId: 'm1' }]),
          'clicking "Tirar mashup" removes the bridge song', screen.asked())
      }
    }
    screen.close()
  }

  const selectType = (root: HTMLElement) => {
    const label = [...root.querySelectorAll<HTMLLabelElement>('label')].find(el => el.firstChild?.textContent?.trim() === 'Tipo')
    return label?.htmlFor ? root.querySelector<HTMLSelectElement>(`#${CSS.escape(label.htmlFor)}`) : null
  }
  const setSelectValue = (select: HTMLSelectElement, value: string) => {
    const setter = Object.getOwnPropertyDescriptor(HTMLSelectElement.prototype, 'value')!.set!
    flushSync(() => {
      setter.call(select, value)
      select.dispatchEvent(new Event('change', { bubbles: true }))
    })
  }

  // 2. Editor: choosing Mashup and clicking Salvar transição calls makeMashup with voice and base.
  {
    const screen = open({
      ...editing.state,
      editor: { ...editing.state.editor, suggestion: undefined, mashup: { voiceId: 'mare', reason: 'Mesmo ritmo e tom.' } },
    })
    await pass(20)
    const select = selectType(screen.place.querySelector('.editor')!)
    const mashupOption = [...select?.options ?? []].find(opt => opt.value === 'mashup')
    expect(!!select && !!mashupOption && !mashupOption.disabled, 'editor offers Mashup option in Tipo select', select?.outerHTML ?? 'none')
    if (select && mashupOption) {
      setSelectValue(select, 'mashup')
      await pass(20)
      screen.asked()
      button(screen.place.querySelector('.editor')!, 'Salvar transição')?.click()
      await pass(20)
      expect(JSON.stringify(screen.asked()) === JSON.stringify([{ type: 'makeMashup', voiceId: 'mare', baseId: 'brisa' }]),
        'picking Mashup and clicking Salvar transição calls makeMashup', screen.asked())
    }
    screen.close()
  }

  // 3. Editor with active bridge: choosing a regular transition and clicking Salvar transição calls applyTransition.
  {
    const screen = open({
      ...editing.state,
      editor: { ...editing.state.editor, suggestion: undefined, mashup: { voiceId: 'mare', bridgeId: 'm0' } },
    })
    await pass(20)
    const editorEl = screen.place.querySelector<HTMLElement>('.editor')!
    const select = selectType(editorEl)
    expect(select?.value === 'mashup', 'with active bridge, Mashup starts selected', select?.value)
    expect(!!button(editorEl, 'Salvar transição')?.hasAttribute('disabled'),
      'with active bridge unchanged, Salvar transição starts disabled', button(editorEl, 'Salvar transição')?.outerHTML)
    if (select) {
      setSelectValue(select, 'bassSwap')
      await pass(20)
      screen.asked()
      button(editorEl, 'Salvar transição')?.click()
      await pass(20)
      expect(JSON.stringify(screen.asked()) === JSON.stringify([
        { type: 'applyTransition', songId: 'brisa', transition: { type: 'bassSwap', beats: 16 } },
      ]), 'switching from active bridge to Troca de graves calls applyTransition', screen.asked())
    }
    screen.close()
  }

  motion()
}
