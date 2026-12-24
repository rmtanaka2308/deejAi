import { useState, useSyncExternalStore } from 'react'
import { SaveQuestion } from '../components/SaveQuestion'
import { nativeTransport } from '../commandTransport'
import { createRoom } from './connection'
import { Room } from './Room'

/** The Sala screen with the engine behind it. It draws nothing until the engine answers for the first time. */
export function LiveRoom() {
  const [room] = useState(() => createRoom(nativeTransport))
  const state = useSyncExternalStore(room.subscribe, room.state)
  return state && <>
    <Room state={state} act={room.act} />
    <SaveQuestion open={!!state.project?.asking} onAnswer={answer => room.act({ type: 'answerSaveQuestion', answer })} />
  </>
}
