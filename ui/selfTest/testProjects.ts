import { createClient } from '../commands'
import { nativeTransport } from '../commandTransport'
import { until } from './testClosing'

/**
 * Changes projects by the header of the app: from what testCommands() left unsaved to an empty one, and from there to the
 * one that it saved. Whoever follows the project hears of each one. Throws what went wrong. The last project ends with
 * something not saved.
 */
export async function testProjects() {
  const press = async (name: string) => {
    const button = () => [...document.querySelectorAll('button')]
      .find(button => (button.ariaLabel ?? button.innerText) === name)
    await until(button, `There is no button “${name}”`)
    button()!.click()
  }
  const shows = (...texts: string[]) =>
    until(() => texts.every(text => document.body.innerText.includes(text)), `The screen does not show “${texts.join('”, “')}”`)
  const unsaved = () => until(() => document.querySelector('[aria-label="Salvar · Alterações sem salvar"]'),
    'The screen does not say that something is not saved')

  const client = createClient(nativeTransport)
  let songs: number | undefined
  const stop = client.subscribe(({ project }) => { songs = project.media.length }, () => {})
  await until(() => songs !== undefined, 'The first project did not arrive')
  await shows('Fim de tarde')
  await unsaved()
  await press('Projeto')
  await press('Novo projeto')
  await press('Não salvar')
  await shows('Projeto novo', 'Comece com suas músicas')
  await until(() => songs === 0, 'Whoever follows the project did not hear of the new one')
  await press('Abrir projeto')
  await shows('Fim de tarde', 'Maré')
  await until(() => songs === 1, 'Whoever follows the project did not hear of the one that opened')
  stop()
  const project = await client.read(), sound = await client.readTransport()
  if (!project.ok || project.project?.media.length !== 1 || project.canUndo) throw new Error('The saved project did not open')
  if (!sound.ok || sound.transport?.state !== 'stopped' || sound.transport.sample !== 0)
    throw new Error('The opened project is not stopped at its start')
  if (!(await client.execute({ kind: 'set_volume', targetId: 'master', volumeDb: -3 })).ok) throw new Error('No edit')
  await unsaved()
}
