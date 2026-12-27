import { useState, useSyncExternalStore } from 'react'
import { createChat } from '../chat/connection'
import type { Transport } from '../commands'
import { ChatDock } from '../components/ChatDock'
import { RecoveryQuestion } from '../components/RecoveryQuestion'
import { SaveQuestion } from '../components/SaveQuestion'
import { VersionQuestion } from '../components/VersionQuestion'
import { nativeTransport } from '../commandTransport'
import { createRoom } from './connection'
import { Room } from './Room'

/** The Sala screen with the engine behind it. It draws nothing until the engine answers for the first time. */
export function LiveRoom({ transport = nativeTransport }: { transport?: Transport } = {}) {
  const [room] = useState(() => createRoom(transport))
  const [chat] = useState(() => createChat(transport))
  const state = useSyncExternalStore(room.subscribe, room.state)
  const talk = useSyncExternalStore(chat.subscribe, chat.state)
  return state && <>
    <ChatDock chat={talk} act={chat.act} room={state}><Room state={state} act={room.act} levels={room.levels} /></ChatDock>
    <SaveQuestion open={!!state.project?.asking} onAnswer={answer => room.act({ type: 'answerSaveQuestion', answer })} />
    <RecoveryQuestion project={state.project} act={room.act} />
    <VersionQuestion project={state.project} act={room.act} />
  </>
}
