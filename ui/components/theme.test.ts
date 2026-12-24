import { build } from 'vite'
import { beforeAll, expect, it } from 'vitest'

// Vitest replaces imported CSS with nothing, so read the files. The cast avoids needing Node types.
const { readdirSync, readFileSync } = await import('node:fs' as string)
const read = (path: string): string => readFileSync(path, 'utf8')

/** What the page receives from the new components: each selector with its declarations, out of layers and media queries. */
let css = ''
let rules: { selector: string, declarations: string[] }[] = []
beforeAll(async () => {
  const input = 'components/theme.css'
  const result = await build({ logLevel: 'silent', build: { write: false, minify: false, rollupOptions: { input } } })
  const files = [result].flat().flatMap(r => 'output' in r ? r.output : [])
  css = files.map(f => f.type === 'asset' ? String(f.source) : '').join('').replace(/\/\*[^]*?\*\//g, '')
  rules = [...css.matchAll(/([^{};]+)\{([^{}]*)\}/g)].map(([, selector, inside]) => ({
    selector: selector.trim(),
    // The variables only matter where a declaration uses them.
    declarations: inside.split(';').map(d => d.trim()).filter(d => d && !d.startsWith('--')),
  })).filter(({ selector, declarations }) => declarations.length && !selector.startsWith('@property'))
}, 60_000)

it('reaches nothing of the Sala', () => {
  const classes = (text: string) => [...text.matchAll(/\.((?:\\.|[\w-])*[a-z](?:\\.|[\w-])*)/g)].map(m => m[1])
  const sala = new Set(classes(read('room/room.css')))
  expect(sala).toContain('player')
  expect(rules.length).toBeGreaterThan(20)
  // A rule needs a class that the Sala does not use, or the mark that shadcn/ui puts on what it draws.
  const loose = rules.map(r => r.selector).filter(selector => selector !== ':root').flatMap(s => s.split(/,(?![^(]*\))/))
    .filter(s => !s.includes('[data-slot') && (!classes(s).length || classes(s).some(c => sala.has(c))))
  expect(loose).toEqual([])
})

it('takes colors, spaces, sizes and times from the tokens only', () => {
  const tokens = read('../docs/design/tokens.css')
  const drawn = rules.filter(r => r.selector !== ':root').flatMap(r => r.declarations)
  const used = [...drawn.join(';').matchAll(/var\((--(?!tw-)[\w-]+)/g)].map(m => m[1])
  expect(new Set(used).size).toBeGreaterThan(10)
  for (const name of new Set(used)) expect(tokens).toContain(name + ':')
  // The same rule as the Sala: lines may be 1, 2 or 4 px thick. Everything else has a token.
  const loose = /#[\da-f]{3,8}\b|\b(?:rgb|hsl|oklch)|(?<![\w.-])(?!(?:1|2|4)px)[\d.]*[1-9][\d.]*(?:px|r?em|m?s)\b/i
  expect(drawn.filter(d => loose.test(d))).toEqual([])
})

it('brings nothing from outside the app', () => {
  expect(css).not.toMatch(/url\(|@import|@font-face/)
  const sources = readdirSync('components').filter((name: string) => name.endsWith('.tsx'))
  expect(sources).not.toEqual([])
  // Another project, whose terms do not suit ours. The official one is github.com/shadcn-ui/ui.
  for (const name of sources) expect(read('components/' + name)).not.toContain('shadcn.io')
})
