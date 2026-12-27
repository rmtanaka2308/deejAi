// The Markdown that the AI writes. It read names of songs from anyone, so nothing in it is trusted: HTML stays as text,
// and only a web address counts as one. What is drawn is in components/ChatAnswer.tsx.
import type { ReactElement, ReactNode } from 'react'
import Markdown, { type Options } from 'react-markdown'
import remarkGfm from 'remark-gfm'

type Node = { type: string, value?: string, children?: Node[] }

/** The AI counts on each of its line breaks, and inside a table it can only write them as <br>. */
function keepLines(node: Node) {
  node.children = node.children?.flatMap(child => {
    if (child.type === 'html' && /^<br\s*\/?>$/i.test(child.value!)) return [{ type: 'break' }]
    if (child.type === 'text') return child.value!.split(/\n[ \t]*/)
      .flatMap((value, i) => i ? [{ type: 'break' }, { type: 'text', value }] : [{ type: 'text', value }])
    keepLines(child)
    return [child]
  })
}

export const markdown = {
  // One ~ means about, as in ~120 BPM.
  remarkPlugins: [[remarkGfm, { singleTilde: false }], () => keepLines],
  remarkRehypeOptions: { footnoteLabel: 'Notas', footnoteBackContent: '' },
  urlTransform: url => /^https?:\/\//i.test(url) ? url : '',
} satisfies Options

/** The boxes of a list of tasks, as text. */
export const box = (checked?: boolean) => checked ? '☑' : '☐'

const sentence = (text: string) => text.trim() && text.trim() + (/[.:;?!…]$/.test(text.trim()) ? ' ' : '. ')

function speak(node: ReactNode): string {
  if (Array.isArray(node)) return node.map(speak).join('')
  if (typeof node === 'string') return node
  if (!node || typeof node !== 'object' || !('props' in node)) return ''
  const { type, props } = node as ReactElement<{ children?: ReactNode, alt?: string, checked?: boolean, start?: number }>
  if (type === 'ol') {
    const items = [props.children].flat().filter(child => typeof child === 'object')
    return items.map((item, i) => `${(props.start ?? 1) + i}. ${speak(item)}`).join('')
  }
  const inside = speak(props.children)
  switch (type) {
    case 'img': return props.alt ?? ''
    case 'input': return box(props.checked)
    case 'br': return ' '
    case 'th': case 'td': return inside.trim() + ', '
    case 'tr': return sentence(inside.trim().replace(/,$/, ''))
    case 'p': case 'li': case 'pre': case 'h1': case 'h2': case 'h3': case 'h4': case 'h5': case 'h6': return sentence(inside)
    default: return inside
  }
}

/** The answer for who hears the screen, without the signs. The parser is the same one, so both always agree. */
export const spokenAnswer = (answer: string) => speak(Markdown({ ...markdown, children: answer })).replace(/\s+/g, ' ').trim()

/**
 * The answer in parts that do not depend on each other, so a piece that arrives draws only the last one again.
 * `inCode`: the last part is a block of code that did not end.
 */
export function splitAnswer(answer: string) {
  let fence = '', empty = false
  const parts: string[][] = [[]]
  // A definition, as [1]: https://…, serves the whole answer.
  const whole = /^ {0,3}\[[^\]]+\]:/m.test(answer)
  for (const line of answer.split('\n')) {
    // After an empty line, a list may go on with another item or with an indented text.
    if (empty && !fence && !whole && !/^(?:\s|$|(?:[-*+]|\d+[.)])(?:\s|$))/.test(line)) parts.push([])
    parts.at(-1)!.push(line)
    empty = !line.trim()
    const [, mark, rest] = /^\s*(`{3,}(?!.*`)|~{3,})(.*)/.exec(line) ?? []
    if (mark && !fence) fence = mark
    else if (mark?.startsWith(fence) && !rest.trim()) fence = ''
  }
  return { parts: parts.map(lines => lines.join('\n')), inCode: !!fence }
}

/** Closes what is still open at the end of a line, and leaves out a sign that has nothing after it yet. */
function closeLine(line: string): string {
  const open: string[] = []
  for (let i = 0; i < line.length;) {
    const rest = line.slice(i), before = line[i - 1] ?? ' ', last = open.at(-1)
    const sign = /^(?:\\.|`+|\*\*|\*|~~|__|_)/.exec(rest)?.[0]
    const after = sign && rest[sign.length]
    if (sign?.startsWith('`')) {
      const end = line.indexOf(sign, i + sign.length)
      if (!after) return closeLine(line.slice(0, i))
      if (end < 0) {
        open.push(sign)
        break
      }
      i = end + sign.length
    } else if (!sign || sign.startsWith('\\')) i += sign?.length ?? 1
    else if (after && /\S/.test(after) && /[\s([{"'“‘*_~]/.test(before)) {
      open.push(sign)
      i += sign.length
    } else if (last && rest.startsWith(last) && /\S/.test(before)) {
      open.pop()
      i += last.length
    } else if (!after) return closeLine(line.slice(0, i))
    else i += sign.length
  }
  return open.length ? line.trimEnd() + open.reverse().join('') : line
}

/**
 * The last part while it arrives, so that no sign shows before what it does is known: **bold is already bold, and a table
 * waits for the line that says it is one. What is held back is only the end, and the next pieces bring it.
 */
export function arrivingPart(part: string, inCode: boolean) {
  // Inside a block of code every sign is text.
  if (inCode) return part.replace(/\n[ \t]*`{1,2}$/, '')
  const lines = part.split('\n')
  // A line with only signs may become a list, a title, a rule or a table.
  if (/^[\s>]*(?:\d+[.)]?)?[-=*_#+|:`~\s]*$/.test(lines.at(-1)!)) lines.pop()
  let table = lines.length
  while (table && /^\s*\|/.test(lines[table - 1])) table--
  if (table === lines.length - 1) lines.pop()
  const end = lines.pop()
  if (end === undefined) return ''
  const cell = /^\s*\|/.test(end) ? end.lastIndexOf('|') + 1 : 0
  const tail = end.slice(cell).replace(/!?\[([^\][]*)\]\([^)]*$/, '$1')
  return [...lines, end.slice(0, cell) + closeLine(tail)].join('\n')
}
