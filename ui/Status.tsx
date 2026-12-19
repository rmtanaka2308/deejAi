type StatusProps = { version: string; status: string; error: string }

export function Status({ version, status, error }: StatusProps) {
  if (error) return <p role="alert">{error}</p>
  return <>
    <p>{version ? `Versão ${version}` : 'Conectando ao motor…'}</p>
    <p role="status">{status}</p>
  </>
}
