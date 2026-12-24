import { createClient } from '../commands'
import { nativeTransport } from '../commandTransport'
import { until } from './testClosing'

/**
 * Changes projects by the menu of the app: from what testCommands() left unsaved to an empty one, and from there to the
 * one that it saved. Throws what went wrong. The last project ends with something not saved.
 */
export async function testProjects() {
  const press = async (name: string) => {
    const button = () => [...document.querySelectorAll('button')].find(({ innerText }) => innerText === name)
    await until(button, `There is no button “${name}”`)
    button()!.click()
  }
  const shows = (...texts: string[]) =>
    until(() => texts.every(text => document.body.innerText.includes(text)), `The screen does not show “${texts.join('”, “')}”`)

  await shows('Fim de tarde · Alterações sem salvar')
  await press('Projeto')
  await press('Novo projeto')
  await press('Não salvar')
  await shows('Projeto novo', 'Comece com suas músicas')
  await press('Projeto')
  await press('Abrir…')
  await shows('Fim de tarde', 'Maré')
  const client = createClient(nativeTransport)
  const project = await client.read(), sound = await client.readTransport()
  if (!project.ok || project.project?.media.length !== 1 || project.canUndo) throw new Error('The saved project did not open')
  if (!sound.ok || sound.transport?.state !== 'stopped' || sound.transport.sample !== 0)
    throw new Error('The opened project is not stopped at its start')
  if (!(await client.execute({ kind: 'set_volume', targetId: 'master', volumeDb: -3 })).ok) throw new Error('No edit')
  await shows('Fim de tarde · Alterações sem salvar')
}
