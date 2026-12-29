// Acceptance tests for the formatting of the answers of the AI (#462): what is drawn, what is never drawn and what a
// reader hears. What scrolls and what is copied need a page: selfTest/testChat.tsx.
import { renderToStaticMarkup } from 'react-dom/server'
import { expect, it } from 'vitest'
import { ChatAnswer } from '../components/ChatAnswer'
import { ChatDock } from '../components/ChatDock'
import type { ChatTurn } from '../contract.generated'
import { scenes } from '../room/scenes'
import { splitAnswer } from './markdown'
import { chatScenes } from './scenes'
import { chatAnnouncement } from './texts'

const [turn] = chatScenes.answered.chat.turns
function page(answer: string, rest: Partial<ChatTurn> = {}) {
  const chat = { ...chatScenes.answered.chat, turns: [{ ...turn, answer, ...rest }] }
  return renderToStaticMarkup(<ChatDock chat={chat} act={async () => true} room={scenes.playing.state} opened>{null}</ChatDock>)
}
/** Only the answer, without the classes. */
const draw = (answer: string, state: ChatTurn['state'] = 'done') =>
  page(answer, { state }).split('aria-label="Resposta"')[1].split('</article>')[0].replace(/ class="[^"]*"/g, '')
const text = (html: string) => html.replace(/^[^>]*>/, '').replace(/<[^>]+>/g, ' ').replace(/\s+/g, ' ').trim()
/**
 * What is on the screen while the answer is at this point. Only the answer is drawn, because drawing the rest of the
 * chat for every letter costs most of the test.
 */
const arriving = (answer: string) => text(renderToStaticMarkup(<ChatAnswer text={answer} arriving={true} />))

const owner = `**Ver a fila:** posso listar o que vem.

- **Mudar a ordem** das músicas
- Trocar a *transição*

| Música | Tom | Andamento |
| --- | --- | --- |
| Maré | 8A | 120 |
| Brisa | 9A | 122 |`

it('never sends the automatic label back as a manual request', () => {
  const failed = chatScenes.offline.chat.turns[0]
  const html = page('', { ...failed, automatic: true })
  expect(html).toContain('Rodada automática')
  expect(html).not.toMatch(/Seu pedido|Enviar de novo/)
  const before = chatScenes.first.chat
  const after = { ...before, turns: [{ ...chatScenes.done.chat.turns[0], automatic: true }] }
  expect(chatAnnouncement(before, after)).toMatch(/Rodada automática.*Pulso/)
})

it('draws bold, lists and tables instead of their signs', () => {
  const html = draw(owner)
  expect(html).toContain('<strong>Ver a fila:</strong>')
  expect(html).toContain('<em>transição</em>')
  expect(html.match(/<li>/g)).toHaveLength(2)
  expect(html.match(/<th[ >]/g)).toHaveLength(3)
  expect(html.match(/<td[ >]/g)).toHaveLength(6)
  expect(text(html)).not.toMatch(/\*|\||---/)
})

it('draws titles, numbered lists, code and the breaks of the lines', () => {
  const html = draw('## Plano\n\n3. Maré\n4. Brisa\n\nUse `120 BPM`.\nDepois pare.\n\n```\num\ndois\n```')
  expect(html).toMatch(/<h\d>Plano<\/h\d>/)
  expect(html).toContain('<ol start="3">')
  expect(html).toContain('<code>120 BPM</code>')
  expect(html).toMatch(/<br\/>\s*Depois pare\./)
  expect(html).toMatch(/<pre><code>um\ndois\n?<\/code><\/pre>/)
  expect(draw('| a |\n| - |\n| um<br>dois |')).toMatch(/um<br\/>\s*dois/)
})

it('never turns the answer into HTML that runs', () => {
  const html = draw(['<script>alert(1)</script>', 'Oi <img src=x onerror=alert(1)> <b onclick="a()">Remix</b>', '<iframe src="https://exemplo.invalid"></iframe>',
    '<style>*{display:none}</style>', '<a href="javascript:alert(1)">x</a>'].join('\n\n'))
  expect(html).not.toMatch(/<(script|img|iframe|style|a|b|svg|object|form)[\s>]/i)
  // It is only text, as a name with these signs would be.
  expect(html).toContain('&lt;script&gt;')
  expect(text(html)).toContain('Remix')
})

it('loads no image and links nowhere, but tells the address', () => {
  const html = draw(['![capa do disco](https://exemplo.invalid/a.png)', '[o site](https://exemplo.invalid/pagina)', 'https://exemplo.invalid/solto',
    '[isto](javascript:alert(1)) [aquilo](data:text/html,oi) [arquivo](file:///c:/x) [dentro](/index.html)', '![x][r]\n\n[r]: https://exemplo.invalid/r.png'].join('\n\n'))
  expect(html).not.toMatch(/<(img|a)[\s>]|href=|src=/)
  expect(text(html)).toContain('capa do disco')
  expect(text(html)).not.toContain('a.png')
  expect(text(html)).toMatch(/o site \(\s*https:\/\/exemplo\.invalid\/pagina\s*\)/)
  expect(html.match(/exemplo\.invalid\/solto/g)).toHaveLength(1)
  expect(text(html)).toContain('isto aquilo arquivo dentro')
  expect(html).not.toMatch(/javascript:|data:|file:/)
})

it('keeps the request of the person as plain text', () => {
  expect(page('Certo.', { request: [{ kind: 'text', text: '**Sobe** | <b>isto</b>' }] })).toContain('**Sobe** | &lt;b&gt;isto&lt;/b&gt;')
})

// One case per line of the answer, each with its own time limit, and every letter still checked in order.
const blocks = owner.split(/(?<=\n)/)
let first = 1
const arrivalCases: [string, number, number][] = blocks.map((block, i) => {
  const range: [string, number, number] = [`part ${i + 1} of ${blocks.length}`, first, first + block.length - 1]
  first += block.length
  return range
})

it.each(arrivalCases)('shows no loose signs while the answer arrives (%s)', (_, from, to) => {
  for (let end = from; end <= to; ++end) {
    const shown = arriving(owner.slice(0, end))
    expect(shown, JSON.stringify(owner.slice(0, end))).not.toMatch(/[*|]|--|^- | -$/)
  }
})

it('closes the signs it already knows and holds back what is not known yet while the answer arrives', () => {
  expect(draw('Veja **a fi', 'working')).toContain('<strong>a fi</strong>')
  expect(draw('Use `120', 'working')).toContain('<code>120</code>')
  expect(arriving('Leia [o site](https://exem')).toBe('Leia o site')
  // A line of signs under a text would make it a title for a moment.
  expect(draw('Vou fazer:\n-', 'working')).not.toMatch(/<h\d/)
})

it('does not guess signs that are not formatting, and changes nothing in the final answer', () => {
  for (const answer of ['São 3 * 4 e 3*4', 'O arquivo minha_musica_nova', 'Custa 5 | 6'])
    expect(arriving(answer)).toBe(answer)
  expect(text(draw('Ficou **assim'))).toBe('● Ficou **assim')
  expect(arriving('```\na | b\n**c')).toBe('a | b **c')
})

it('splits a long answer only where the drawing stays the same', () => {
  expect(splitAnswer(owner).parts).toHaveLength(2)
  expect(splitAnswer('a\n\n```\num\n\ndois\n```\n\nb')).toEqual({ parts: ['a\n', '```\num\n\ndois\n```\n', 'b'], inCode: false })
  expect(splitAnswer('1. um\n\n   mais\n\n2. dois').parts).toHaveLength(1)
  expect(splitAnswer('~~~\n```\n\nx')).toEqual({ parts: ['~~~\n```\n\nx'], inCode: true })
  expect(text(draw('[o site][1]\n\nfim\n\n[1]: https://exemplo.invalid/a'))).toContain('o site ( https://exemplo.invalid/a )')
})

it('tells a reader the words, not the signs', () => {
  const chat = { ...chatScenes.answered.chat, turns: [{ ...turn, answer: owner + '\n\n[Site](https://exemplo.invalid/x) ![capa](https://exemplo.invalid/y)' }] }
  const said = chatAnnouncement({ ...chat, turns: [{ ...turn, state: 'working', answer: '' }] }, chat)
  expect(said).not.toMatch(/[*|`]|---/)
  for (const words of ['Ver a fila: posso listar o que vem.', 'Mudar a ordem das músicas', 'Trocar a transição', 'Maré, 8A, 120', 'Site', 'capa'])
    expect(said).toContain(words)
  expect(said).not.toMatch(/músicasTrocar|AndamentoMaré/)
})
