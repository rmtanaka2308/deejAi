import { renderToStaticMarkup } from 'react-dom/server'
import { expect, it } from 'vitest'
import { Status } from './Status'

it('displays the version and the event from the engine', () => {
  const page = renderToStaticMarkup(<Status version="1.2.3" status="Motor conectado." error="" />)
  expect(page).toContain('Versão 1.2.3')
  expect(page).toContain('Motor conectado.')
})

it('displays the connection error', () => {
  const page = renderToStaticMarkup(<Status version="" status="" error="Abra o aplicativo." />)
  expect(page).toContain('role="alert"')
  expect(page).toContain('Abra o aplicativo.')
})
