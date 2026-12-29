import { useState, useSyncExternalStore } from 'react'
import { createChat } from '../chat/connection'
import { createClient, type Transport } from '../commands'
import { ChatDock } from '../components/ChatDock'
import { RecoveryQuestion } from '../components/RecoveryQuestion'
import { SaveQuestion } from '../components/SaveQuestion'
import { StemModelQuestion, type StemModelQuestionProps } from '../components/StemModelQuestion'
import { VersionQuestion } from '../components/VersionQuestion'
import { nativeTransport } from '../commandTransport'
import { bringStemModel } from '../stemModel'
import { createRoom } from './connection'
import { Room } from './Room'

/** The Sala screen with the engine behind it. It draws nothing until the engine answers for the first time. */
export function LiveRoom({ transport = nativeTransport }: { transport?: Transport } = {}) {
  const [question, setQuestion] = useState<StemModelQuestionProps>()
  const [room] = useState(() => {
    const client = createClient(transport)
    const ask = ({ downloadBytes }: { downloadBytes: number }) => new Promise<boolean>(resolve => setQuestion({
      open: true, downloadBytes,
      answer(accepted) {
        setQuestion(question => question && { ...question, open: false })
        resolve(accepted)
      },
    }))
    return createRoom(transport, (show, stop) => bringStemModel(client, ask, show, stop))
  })
  const [chat] = useState(() => createChat(transport))
  const state = useSyncExternalStore(room.subscribe, room.state)
  const talk = useSyncExternalStore(chat.subscribe, chat.state)
  return state && <>
    <ChatDock chat={talk} act={chat.act} room={state}><Room state={state} act={room.act} levels={room.levels} readSpectrum={room.readSpectrum} /></ChatDock>
    <SaveQuestion open={!!state.project?.asking} onAnswer={answer => room.act({ type: 'answerSaveQuestion', answer })} />
    <RecoveryQuestion project={state.project} act={room.act} />
    <VersionQuestion project={state.project} act={room.act} />
    {/* One question at a time. Closing the app does not wait for this one. */}
    {question && <StemModelQuestion {...question} open={question.open && !state.project?.asking} />}
  </>
}
