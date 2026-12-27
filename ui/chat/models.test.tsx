// Acceptance tests for the choice of model and effort (#463, RF-10): what the chat shows of it while the list is closed.
// The list itself needs a page: selfTest/testModels.tsx.
import { renderToStaticMarkup } from 'react-dom/server'
import { expect, it } from 'vitest'
import { ChatDock } from '../components/ChatDock'
import type { ChatAgent } from '../contract.generated'
import { scenes } from '../room/scenes'
import { chatScenes } from './scenes'
import type { ChatState } from './state'

const text = (html: string) => html.replace(/<[^>]+>/g, ' ').replace(/\s+/g, ' ').trim()
function show(chat: ChatState) {
  const html = renderToStaticMarkup(<ChatDock chat={chat} act={async () => true} room={scenes.playing.state} opened>{null}</ChatDock>)
  const [, tag = '', inside = ''] = /(<button[^>]*aria-haspopup="dialog"[^>]*>)(.*?)<\/button>/.exec(html) ?? []
  return { text: text(html), opener: { name: /aria-label="([^"]*)"/.exec(tag)?.[1], shown: text(inside) },
    buttons: [...html.matchAll(/<button[^>]*>(.*?)<\/button>/g)].map(([, inside]) => text(inside)) }
}
const claude = (change: Partial<ChatAgent>): ChatState => {
  const { chat } = chatScenes.models
  return { ...chat, agents: [{ ...chat.agents[0], ...change }, chat.agents[1]] }
}
const sonnet = { id: 'sonnet', name: 'Sonnet 5.6' }

it.each([
  ['the default, without an effort that nobody chose', claude({}), 'Modelo: Opus 5.6', 'Opus 5.6'],
  ['the default with an effort', claude({ effort: 'xhigh' }), 'Modelo: Opus 5.6, esforço muito alto', 'Opus 5.6 Muito alto'],
  ['a model without an effort', claude({ model: sonnet }), 'Modelo: Sonnet 5.6', 'Sonnet 5.6'],
  ['a model with an effort', chatScenes.modelChosen.chat, 'Modelo: Sonnet 5.6, esforço alto', 'Sonnet 5.6 Alto'],
  ['no name when the program told none', chatScenes.modelsMissing.chat, 'Modelo: padrão', 'Modelo padrão'],
  ['what was chosen before, when the list is missing', claude({ models: undefined, model: sonnet }), 'Modelo: Sonnet 5.6', 'Sonnet 5.6'],
  ['a model that is gone', chatScenes.modelGone.chat, 'Modelo: Opus 4, não disponível', 'Opus 4'],
] as [string, ChatState, string, string][])('the button beside the field shows %s', (_, chat, name, shown) => {
  expect(show(chat).opener).toEqual({ name, shown })
})

it('says why a model that is gone stops the requests, and offers the list, before the person tries', () => {
  const page = show(chatScenes.modelGone.chat)
  expect(page.text).toContain('O modelo Opus 4 não está mais disponível no Claude Code. Escolha outro modelo ou volte ao padrão.')
  expect(page.buttons).toContain('Trocar de modelo')
  expect(show(chatScenes.models.chat).buttons).not.toContain('Trocar de modelo')
})
