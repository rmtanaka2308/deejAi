import type { ChatOperation, ChatStatus } from '../contract.generated'

/**
 * What the chat with the AI shows. The app sends it ready to draw, and every text in it is only text, except the
 * answers, which are Markdown (see markdown.ts). It is missing while the app has no chat, and then the screen has no sign of one.
 */
export type ChatState = Omit<ChatStatus, 'revision'> & {
  /** Why the app refused the last action. */
  refusal?: string
}

/** Tells whether the app accepted the action. When it did not, what the person wrote stays in the field. */
export type ChatAct = (action: ChatOperation) => Promise<boolean>
