import { useEffect, useState } from 'react'
import { listenForStatus, requestVersion } from './bridge'

/** Connects the page to the engine when it opens. */
export function useConnection() {
  const [version, setVersion] = useState('')
  const [status, setStatus] = useState('')
  const [error, setError] = useState('')

  useEffect(() => {
    const unsubscribe = listenForStatus(setStatus)
    requestVersion().then(setVersion).catch((reason: unknown) =>
      setError(reason instanceof Error ? reason.message : 'Falha ao conectar ao motor.'))
    return unsubscribe
  }, [])

  return { version, status, error }
}
