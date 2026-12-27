import { memo } from 'react'
import Markdown, { type Components } from 'react-markdown'
import { arrivingPart, box, markdown, splitAnswer } from '../chat/markdown'
import './theme.css'

/** The Sala and the chat have the titles above these. */
const title = (Tag: 'h3' | 'h4' | 'h5' | 'h6'): Components['h1'] => ({ children }) => <Tag className="font-semibold text-cli-accent">{children}</Tag>

/** Every element is drawn here, so nothing of the answer reaches an attribute. */
const components: Components = {
  h1: title('h3'), h2: title('h4'), h3: title('h5'), h4: title('h6'), h5: title('h6'), h6: title('h6'),
  p: ({ children }) => <p>{children}</p>,
  strong: ({ children }) => <strong className="font-semibold">{children}</strong>,
  em: ({ children }) => <em className="italic">{children}</em>,
  del: ({ children }) => <del className="line-through">{children}</del>,
  ul: ({ children }) => <ul className="flex list-disc flex-col gap-1 pl-6 marker:text-cli-muted">{children}</ul>,
  ol: ({ children, start }) => <ol start={start} className="flex list-decimal flex-col gap-1 pl-6 marker:text-cli-muted">{children}</ol>,
  li: ({ children }) => <li>{children}</li>,
  blockquote: ({ children }) => <blockquote className="flex flex-col gap-2 border-l border-cli-line pl-3 text-cli-muted">{children}</blockquote>,
  hr: () => <hr className="border-t border-cli-line" />,
  code: ({ children }) => <code className="rounded-sm bg-cli-surface px-1">{children}</code>,
  pre: ({ children }) => <pre className="rounded-sm bg-cli-surface px-3 py-2 whitespace-pre-wrap [&_code]:p-0">{children}</pre>,
  // The keyboard scrolls it too. A word never breaks to make a column fit: the table scrolls instead.
  table: ({ children }) => <div data-scrolls role="group" aria-label="Tabela" tabIndex={0} className="overflow-x-auto wrap-break-word">
    <table className="border-collapse">{children}</table></div>,
  th: ({ children }) => <th scope="col" className="border-b border-cli-border px-2 py-1 text-left align-bottom font-semibold">{children}</th>,
  td: ({ children }) => <td className="border-b border-cli-line px-2 py-1 align-top">{children}</td>,
  input: ({ checked }) => box(checked),
  // An image would tell another server that the answer was read.
  img: ({ alt }) => alt,
  // The app opens no page but its own, so the person gets the address to copy.
  a: ({ href, children }) => !href || [children, 'http://' + children].some(text => text === href || encodeURI(String(text)) === href)
    ? children : <>{children} (<span className="text-cli-muted">{href}</span>)</>,
}

const Part = memo(({ text }: { text: string }) => <Markdown {...markdown} components={components}>{text}</Markdown>)

/** The answer of the AI, with its formatting. Only the part whose text changes is drawn again, because the Sala needs the time. */
export const ChatAnswer = memo(function ChatAnswer({ text, arriving }: { text: string, arriving: boolean }) {
  const { parts, inCode } = splitAnswer(text)
  if (arriving) parts.push(arrivingPart(parts.pop()!, inCode))
  return <div className="flex min-w-0 flex-1 flex-col gap-2 wrap-anywhere">
    {parts.map((part, i) => <Part key={i} text={part} />)}
  </div>
})
