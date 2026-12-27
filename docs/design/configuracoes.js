// Visual fixtures only. Nothing here looks for programs, runs commands or uses the network.
const $ = (selector, from = document) => from.querySelector(selector)
const app = $('#app'), dialog = $('#window'), live = $('#live')
const demo = { scene: $('#scene'), version: $('#version'), agent: $('#agent'), system: $('#system') }

const paths = {
  gear: 'M12 9a3 3 0 1 0 0 6a3 3 0 0 0 0-6M10.3 3h3.4l.5 2.6 1.9 1.1 2.5-.9 1.7 3-2 1.7v2.2l2 1.7-1.7 3-2.5-.9-1.9 1.1-.5 2.6h-3.4l-.5-2.6-1.9-1.1-2.5.9-1.7-3 2-1.7v-2.2l-2-1.7 1.7-3 2.5.9 1.9-1.1z',
  brand: 'M2 10v4M6 6v12M10 2v20M14 8v8M18 5v14M22 10v4',
  file: 'M14 2H4v20h16V8zM14 2v6h6', folder: 'M3 20V5h7l3 3h8v12z', save: 'M4 3h13l4 4v14H3V3zM8 3v6h8V3M8 21v-8h8v8',
  undo: 'M4 8h10a6 6 0 0 1 0 12h-3M9 3L4 8l5 5', redo: 'M20 8H10a6 6 0 0 0 0 12h3M15 3l5 5-5 5',
  pause: 'M7 4h3v16H7zM14 4h3v16h-3z', play: 'M7 4l12 8-12 8z', next: 'M5 5l11 7-11 7zM19 5v14', back: 'M19 5L8 12l11 7zM5 5v14',
  cli: 'M4 5l7 7-7 7M13 19h7', up: 'M5 15l7-7 7 7', down: 'M5 9l7 7 7-7', send: 'M12 21V3l-8 8m8-8l8 8',
  close: 'M6 6l12 12M6 18L18 6', left: 'M20 12H4l7-7M4 12l7 7', refresh: 'M20 11a8 8 0 1 0-2 6M20 4v7h-7',
  spark: 'M12 3l2 7 7 2-7 2-2 7-2-7-7-2 7-2z', code: 'M8 6l-6 6 6 6M16 6l6 6-6 6M14 4l-4 16',
  done: 'M4 12l5 5L20 6', circle: 'M12 2a10 10 0 1 0 0 20a10 10 0 0 0 0-20M8 12l3 3 5-6',
  download: 'M12 3v12m-5-5l5 5 5-5M4 20h16', key: 'M8 11a5 5 0 1 0 0 10a5 5 0 0 0 0-10M12 12l9-9m-4 4l3 3',
  warn: 'M12 3L2 21h20zM12 10v5m0 2.5v.5', busy: 'M12 3a9 9 0 1 0 9 9', lock: 'M5 11h14v10H5zM8 11V7a4 4 0 0 1 8 0v4',
  bolt: 'M13 2L4 14h7l-1 8 9-12h-7z', eye: 'M2 12c5-8 15-8 20 0c-5 8-15 8-20 0M12 9a3 3 0 1 0 0 6a3 3 0 0 0 0-6',
  copy: 'M9 9h12v12H9zM5 15H3V3h12v2', out: 'M14 4h6v6M20 4L10 14M18 14v6H4V6h6', globe: 'M12 2a10 10 0 1 0 0 20a10 10 0 0 0 0-20M2 12h20M12 2c6 6 6 14 0 20c-6-6-6-14 0-20',
  wait: 'M12 2a10 10 0 1 0 0 20a10 10 0 0 0 0-20M12 6v6l4 2', wand: 'M4 20L16 8M15 3v4M13 5h4M20 10v4M18 12h4',
}
const icon = (key, look = '') => `<svg class="${look}" aria-hidden="true" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linejoin="round" stroke-linecap="round"><path d="${paths[key]}"/></svg>`
const button = (action, key, name, look = '', attrs = '') =>
  `<button data-action="${action}" class="icon ${look}" aria-label="${name}" data-tip="${name}" ${attrs}>${icon(key)}</button>`
/** Part of the Sala that this demonstration does not run. */
const still = key => `<span class="off" aria-hidden="true">${icon(key)}</span>`

const agents = {
  claude: {
    name: 'Claude Code', mark: 'spark', ink: 'var(--track-peach)', account: 'Precisa de um plano pago do Claude.', short: 'Plano pago do Claude',
    help: 'https://code.claude.com/docs/en/troubleshoot-install', program: 'claude', success: 'successfully installed',
    windows: { install: 'irm https://claude.ai/install.ps1 | iex', path: '& "$HOME\\.local\\bin\\claude.exe" auth login' },
    linux: { install: 'curl -fsSL https://claude.ai/install.sh | bash', path: '~/.local/bin/claude auth login' },
    login: 'claude auth login', update: 'claude update',
  },
  codex: {
    name: 'Codex', mark: 'code', ink: 'var(--track-mint)', account: 'Usa a sua conta do ChatGPT.', short: 'Conta do ChatGPT',
    help: 'https://learn.chatgpt.com/docs/codex/cli', program: 'codex', success: 'installed successfully',
    windows: { install: 'powershell -ExecutionPolicy ByPass -c "irm https://chatgpt.com/codex/install.ps1 | iex"',
      path: '& "$env:LOCALAPPDATA\\Programs\\OpenAI\\Codex\\bin\\codex.exe" login' },
    linux: { install: 'curl -fsSL https://chatgpt.com/codex/install.sh | sh', path: '~/.local/bin/codex login' },
    login: 'codex login', update: 'codex update',
  },
}
const states = {
  ready: ['circle', 'Pronto', 'good'], missing: ['download', 'Não instalado', ''], login: ['key', 'Falta entrar na conta', 'todo'],
  checking: ['busy', 'Verificando…', ''], outdated: ['warn', 'Versão antiga', 'bad'], error: ['warn', 'Não respondeu', 'bad'],
  locked: ['lock', 'Ainda não liberado no deejAi', ''],
}
const mark = agent => `<span class="badge" style="--ink:${agents[agent].ink}">${icon(agents[agent].mark)}</span>`

let status, chosen, askFirst, suggest, chat, settings, guide, origin, missed, text, timers = []
const later = (run, wait) => timers.push(setTimeout(run, wait))
const say = message => { live.textContent = live.textContent === message ? message + '\u00a0' : message }
const other = agent => agent === 'claude' ? 'codex' : 'claude'

function agentRow(agent) {
  const now = status[agent], [key, label, tone] = states[now], { name } = agents[agent]
  const act = { missing: 'Instalar', login: 'Entrar', outdated: 'Resolver', error: 'Resolver' }[now]
  return `<div class="agent">
    <label><input type="radio" name="agent" id="use-${agent}" value="${agent}" ${chosen === agent ? 'checked' : ''}
      ${now !== 'ready' && chosen !== agent ? 'disabled' : ''}>${mark(agent)}
      <span><strong>${name}</strong><span class="state ${tone}">${icon(key, now === 'checking' ? 'spin' : '')}${label}</span></span></label>
    ${act ? `<button data-action="guide" data-agent="${agent}" aria-label="${act} ${name}">${act}</button>` : ''}
  </div>`
}
const modes = { false: 'A IA muda na hora. Dá para desfazer.', true: 'Você vê cada mudança antes e aceita ou recusa.' }
function settingsBody() {
  const busy = Object.values(status).includes('checking')
  return `<div class="body">
    <section class="group" aria-labelledby="ai"><div class="row"><h3 id="ai">Assistente IA</h3>
      <button class="icon push" data-action="checkAll" aria-label="Verificar de novo" data-tip="Verificar de novo" aria-busy="${busy}">${icon('refresh', busy ? 'spin' : '')}</button></div>
      <div class="cards" role="radiogroup" aria-label="IA que responde no chat">${agentRow('claude')}${agentRow('codex')}</div>
    </section>
    <section class="group"><div class="row"><h3 id="changes">Mudanças da IA</h3></div>
      <div class="segments" role="radiogroup" aria-labelledby="changes" aria-describedby="mode">
        <label><input type="radio" name="mode" id="direct" value="false" ${askFirst ? '' : 'checked'}>${icon('bolt')}Aplicar direto</label>
        <label><input type="radio" name="mode" id="first" value="true" ${askFirst ? 'checked' : ''}>${icon('eye')}Aprovar antes</label>
      </div><small id="mode">${modes[askFirst]}</small>
    </section>
    <section class="group"><div class="row"><h3>Fila</h3></div>
      <label class="switch">${icon('wand')}<span>Sugerir a próxima música</span><input type="checkbox" role="switch" id="suggest" ${suggest ? 'checked' : ''}></label>
    </section></div>`
}
const bar = (title, back, key = '') => `<div class="top">${back ? button('back', 'left', 'Voltar', 'back') : ''}
  <h2 class="title" id="heading">${key}${title}</h2>${button('close', 'close', 'Fechar')}</div>`

function command(value) {
  return `<div class="command"><code class="${value.length > 48 ? 'long' : ''}">${value.replaceAll('&', '&amp;')}</code>
    <button data-action="copy" data-text="${value.replaceAll('&', '&amp;').replaceAll('"', '&quot;')}">${icon('copy')}Copiar</button></div>`
}
function openTerminal(fresh) {
  const windows = demo.system.value === 'windows'
  return `<li><span class="badge">${icon('cli')}</span><span>${fresh ? 'Abra um Terminal novo' : 'Abra o Terminal'}</span>
    <span class="keys">${windows ? '<kbd>⊞ Windows</kbd> digite <kbd class="typed">powershell</kbd> <kbd>Enter</kbd>'
      : '<kbd>Ctrl</kbd><kbd>Alt</kbd><kbd>T</kbd> ou procure “Terminal”'}</span></li>`
}
const paste = value => `<li><span class="badge">${icon('copy')}</span><span>Copie, cole lá e aperte Enter</span>
  ${command(value)}<span class="keys">Colar: ${demo.system.value === 'windows' ? '<kbd>Ctrl</kbd><kbd>V</kbd>' : '<kbd>Ctrl</kbd><kbd>Shift</kbd><kbd>V</kbd>'}</span></li>`
const help = (agent, more = '') => `<details><summary>Deu algum problema?</summary><div>${more}
  <a class="link" href="${agents[agent].help}" target="_blank" rel="noreferrer">${icon('out')}Ajuda oficial (em inglês)</a></div></details>`
const secret = `<small class="note">${icon('lock')}<span>Você entra pelo navegador. O deejAi nunca vê a sua senha.</span></small>`
const notice = message => `<p class="alert note">${icon('warn')}<span>${message}</span></p>`
const checkButton = (busy, name = 'Verificar de novo') => `<button class="primary" data-action="check" id="check" aria-busy="${busy}">
  ${icon('refresh', busy ? 'spin' : '')}${busy ? 'Verificando…' : name}</button>`

function stepper(at) {
  return `<ol class="steps">${[['download', 'Instalar'], ['key', 'Entrar'], ['done', 'Pronto']].map(([key, name], i) =>
    `<li class="${i < at || at === 2 ? 'done' : i === at ? 'current' : ''}" ${i === at ? 'aria-current="step"' : ''}>
      <span>${icon(i < at ? 'done' : key)}</span><b>${name}</b></li>`).join('')}</ol>`
}
/** `step` stays on the screen while the app checks, so nothing jumps. */
function guideBody() {
  const { agent, step, busy } = guide
  if (step === 'choose') return bar('Qual IA você quer usar?', false) + `<div class="body">
    <div class="picks">${['claude', 'codex'].map(id => `<button data-action="pick" data-agent="${id}">${mark(id)}${agents[id].name}<small>${agents[id].short}</small></button>`).join('')}</div>
    <small class="note">${icon('lock')}<span>A IA roda no seu computador, com a sua conta. O deejAi nunca vê a sua senha.</span></small></div>`
  const { name, account, success, program, login, update, ...rest } = agents[agent], system = demo.system.value, own = rest[system]
  const back = guide.from === 'settings' || guide.from === 'choose'
  const title = { missing: `Instalar o ${name}`, login: `Entrar no ${name}`, ready: name, checking: name, outdated: `Atualizar o ${name}`, error: name }[step]
  const head = bar(title, back, mark(agent))
  if (step === 'checking') return head + `<div class="body"><div class="big soft"><span>${icon('busy', 'spin')}</span>
    <h3 class="title">Procurando o ${name}…</h3><p>Leva alguns segundos.</p></div></div>`
  if (step === 'ready') return head + `<div class="body">${stepper(2)}<div class="big"><span class="success">${icon('done')}</span>
    <h3 class="title">Tudo pronto</h3><p class="soft">Peça uma música, uma troca ou uma ordem nova para a fila.</p></div></div>
    <div class="foot"><button class="primary" data-action="talk">${icon('cli')}Conversar com o ${name}</button></div>`
  if (step === 'error') return head + `<div class="body"><div class="big"><span class="error">${icon('warn')}</span>
    <h3 class="title">O ${name} demorou demais para responder.</h3>
    <p class="soft">Logo depois de instalar, o antivírus pode segurar o programa por alguns segundos.</p></div>${help(agent)}</div>
    <div class="foot">${checkButton(busy)}</div>`
  if (step === 'outdated') return head + `<div class="body">${notice(`Este ${name} é antigo e ainda não funciona com o deejAi.`)}
    <ol class="does">${openTerminal()}${paste(update)}</ol>${help(agent)}</div><div class="foot">${checkButton(busy)}</div>`
  if (step === 'login') return head + `<div class="body">${stepper(1)}
    ${missed ? notice('Ainda falta entrar na conta. Termine no navegador e verifique de novo.') : ''}
    <ol class="does">${openTerminal(true)}${paste(login)}
      <li><span class="badge">${icon('globe')}</span><span>Entre na conta no navegador que abrir</span></li></ol>
    ${secret}${help(agent, `<span>O Terminal não reconhece “${program}”? Use este comando:</span>${command(own.path)}`)}</div>
    <div class="foot">${checkButton(busy)}</div>`
  return head + `<div class="body">${stepper(0)}
    ${missed ? notice(`Não encontramos o ${name}. Espere o Terminal terminar e verifique de novo.`) : ''}
    <ol class="does">${openTerminal()}${paste(own.install)}
      <li><span class="badge">${icon('wait')}</span><span>Espere aparecer “${success}”</span>
        <small>Pode ficar parado por alguns minutos.${agent === 'codex' ? ' Se perguntar “Start Codex now?”, responda N.' : ''}</small></li></ol>
    ${help(agent, agent === 'claude' && system === 'windows' ? '<span>“irm” não foi reconhecido? Essa janela é o Prompt de Comando. Abra o PowerShell.</span>' : '')}</div>
    <div class="foot"><small>${account}</small>${checkButton(busy)}</div>`
}

function room() {
  const songs = [['Seda Lunar', 'Caio Luz', '04:12', 75], ['Bonde de Sal', 'Sol Prado', '03:18', 115], ['Névoa de Anil', 'Lia Vale', '03:56', 240]]
  const page = settings && demo.version.value === 'b'
  const ready = status[chosen] === 'ready'
  return `<header class="room-header"><div class="brand">${icon('brand')}<span>deej<b>Ai</b></span></div><h1 class="title">Sala</h1>
    <div class="icons">${still('file')}${still('folder')}${still('save')}</div><span class="soft name">Projeto novo</span>
    <div class="icons push">${still('undo')}${still('redo')}${button('settings', 'gear', 'Configurações', '', `id="gear" aria-expanded="${settings}"`)}</div></header>
    <section class="panel player" aria-label="Tocando agora"><div class="now"><small>Tocando agora</small><h2 class="title name">Luz de Baunilha</h2><small>Lia Vale</small></div>
      <div class="controls">${still('back')}<span class="round off" aria-hidden="true">${icon('pause')}</span>${still('next')}</div>
      <div class="next"><small>A seguir</small><h2 class="title name">Seda Lunar</h2><small>Caio Luz</small></div>
      <div class="progress accent" aria-hidden="true"><span class="bar"><i></i></span></div></section>
    <main class="queue">${page ? `<section class="panel page" aria-labelledby="page">
      <div class="top">${button('close', 'left', 'Voltar à fila', 'back')}<h2 class="title" id="page">Configurações</h2></div>${settingsBody()}</section>`
    : `<h2 class="title">Fila · 3</h2><ol class="songs">${songs.map(([name, artist, time, hue]) =>
      `<li style="--ink:oklch(var(--song-lightness) var(--song-strength) ${hue})"><i></i><span class="grow"><strong>${name}</strong> <small>${artist}</small></span><small class="number">${time}</small></li>`).join('')}</ol>`}</main>
    <footer><div><div class="row"><button data-action="chat" id="chat" aria-expanded="${chat}">${icon('cli', 'accent-cli')}Assistente IA${icon(chat ? 'down' : 'up')}</button>
      ${ready ? `<small>${agents[chosen].name}</small>` : ''}</div>
      ${chat ? `${ready ? '' : `<div class="row"><small class="grow">Conecte uma IA para conversar.</small>
        <button class="connect" data-action="connect" id="connect">${icon('key')}Conectar</button></div>`}
      <div class="prompt"><b aria-hidden="true">&gt;</b><input id="prompt" aria-label="Pedido" autocomplete="off" placeholder="Escreva seu pedido…">
        ${button('ask', 'send', 'Enviar pedido')}</div>` : ''}</div></footer>`
}

function render(focus) {
  const kept = focus ?? document.activeElement?.id
  const scroll = $('.body', dialog)?.scrollTop ?? 0
  app.innerHTML = room()
  if (chat) {
    $('#prompt').value = text
    $('#prompt').oninput = event => { text = event.target.value }
  }
  const inWindow = guide || settings && demo.version.value === 'a'
  // Drawing the same window again must not play its entrance again.
  if (inWindow) {
    const card = guide ? guideBody() : bar('Configurações') + settingsBody()
    dialog.innerHTML = card
    if (!dialog.open) dialog.showModal()
    if (focus === undefined) $('.body', dialog).scrollTop = scroll
  } else {
    dialog.close()
    dialog.innerHTML = ''
  }
  if (kept) (document.getElementById(kept) ?? (inWindow ? $('#check, #use-claude, button', dialog) : null))?.focus()
}
/** The first useful thing of the step gets the focus. */
function enterStep() {
  render()
  const first = guide.step === 'choose' ? '.picks button' : guide.step === 'ready' ? '[data-action=talk]' : guide.step === 'error' ? '#check'
    : guide.step === 'checking' ? '[data-action=close]' : '[data-action=copy]'
  $(first, dialog).focus({ preventScroll: true })
  $('.body', dialog).scrollTop = 0
}
function openGuide(agent, from) {
  missed = false
  const step = agent ? status[agent] : 'choose'
  if (!guide) origin = from
  guide = { agent, step, from }
  enterStep()
}
function openSettings(focus = 'use-' + (status[chosen] ? chosen : 'claude')) {
  settings = true
  guide = undefined
  render(focus)
  // A radio that cannot be used takes no focus.
  if (document.activeElement.id !== focus) $('.agent button, .agent input:enabled')?.focus()
}
/** Sending or connecting without an AI. Asks which one only when there is a choice. */
function connect() {
  const usable = ['claude', 'codex'].filter(id => status[id] !== 'locked')
  openGuide(chosen ?? (usable.length === 1 ? usable[0] : undefined), 'chat')
}
function closeAll() {
  const back = settings || origin === 'settings' ? 'gear' : chat ? 'prompt' : 'chat'
  timers.forEach(clearTimeout)
  if (guide?.busy) guide.busy = false
  settings = false
  guide = origin = undefined
  render(back)
}
/** Esc and the arrow go back one level at a time. */
function goBack() {
  if (guide?.from === 'choose') return openGuide(undefined, 'chat')
  if (guide?.from === 'settings') {
    const { agent } = guide
    return openSettings(status[agent] === 'ready' ? 'use-' + agent : undefined)
  }
  closeAll()
}
function check() {
  const { agent, step } = guide
  if (guide.busy) return
  guide.busy = true
  missed = false
  render('check')
  say('Verificando…')
  later(() => {
    guide.busy = false
    if (guide.fails) {
      guide.fails = false
      missed = true
      render('check')
      return say($('.alert', dialog).textContent)
    }
    status[agent] = { missing: 'login', login: 'ready', outdated: 'ready', error: 'ready' }[step]
    if (status[agent] === 'ready' && status[chosen] !== 'ready') chosen = agent
    guide.step = status[agent]
    enterStep()
    say(guide.step === 'ready' ? agents[agent].name + ' pronto.' : 'Instalado. Agora entre na conta.')
  }, 1400)
}
function checkAll() {
  const before = { ...status }
  for (const id in status) if (status[id] !== 'locked') status[id] = 'checking'
  render()
  say('Verificando…')
  later(() => { status = before; render(); say('Verificação concluída.') }, 1400)
}
async function copy(node) {
  try {
    await navigator.clipboard.writeText(node.dataset.text)
  } catch {
    getSelection().selectAllChildren(node.previousElementSibling)
    document.execCommand('copy')
  }
  node.innerHTML = icon('done') + 'Copiado'
  node.classList.add('copied')
  say('Comando copiado.')
  setTimeout(() => {
    node.innerHTML = icon('copy') + 'Copiar'
    node.classList.remove('copied')
  }, 2000)
}

const fixtures = {
  room: {}, ask: { chat: true, text: 'Coloque algo mais calmo depois desta' },
  today: { claude: 'ready', codex: 'locked', chosen: 'claude', settings: true },
  none: { settings: true }, mixed: { claude: 'ready', codex: 'login', chosen: 'claude', settings: true },
  checkingAll: { claude: 'checking', codex: 'checking', chosen: 'claude', settings: true },
  broken: { claude: 'outdated', codex: 'error', chosen: 'claude', settings: true },
  choose: { step: 'choose' }, missing: { step: 'missing' }, notFound: { step: 'missing', missed: true }, login: { step: 'login' },
  checking: { step: 'checking' }, ready: { step: 'ready' }, outdated: { step: 'outdated' }, error: { step: 'error' },
}
function reset() {
  timers.forEach(clearTimeout)
  timers = []
  const scene = fixtures[demo.scene.value], agent = demo.agent.value
  status = { claude: scene.claude ?? 'missing', codex: scene.codex ?? 'missing' }
  chosen = scene.chosen
  askFirst = false
  suggest = true
  chat = scene.chat ?? !!scene.step
  text = scene.text ?? ''
  settings = false
  guide = origin = undefined
  missed = false
  if (dialog.open) dialog.close()
  if (scene.step && scene.step !== 'choose') {
    status[agent] = scene.step
    if (scene.step === 'ready') chosen = agent
  }
  if (scene.settings) openSettings()
  else if (scene.step) {
    openGuide(scene.step === 'choose' ? undefined : agent, 'chat')
    // The first check of "Não instalada" does not find it, as when the person goes too fast.
    guide.fails = demo.scene.value === 'missing'
    if (scene.missed) { missed = true; render('check') }
  } else render(chat ? 'prompt' : undefined)
  const query = new URLSearchParams(Object.entries(demo).map(([key, node]) => [key, node.value]))
  history.replaceState(null, '', '#' + query)
}

document.addEventListener('click', event => {
  const node = event.target.closest('[data-action]')
  if (!node || node.ariaBusy === 'true') return
  const { action, agent } = node.dataset
  switch (action) {
    case 'settings': return settings ? closeAll() : openSettings()
    case 'close': return closeAll()
    case 'back': return goBack()
    case 'guide': return openGuide(agent, 'settings')
    case 'pick': return openGuide(agent, 'choose')
    case 'connect': return connect()
    case 'check': return check()
    case 'checkAll': return checkAll()
    case 'copy': return copy(node)
    case 'chat': chat = !chat; return render(chat ? 'prompt' : 'chat')
    case 'ask': return ask()
    case 'talk':
      chosen = guide.agent
      settings = false
      guide = origin = undefined
      chat = true
      return render('prompt')
  }
})
function ask() {
  if (!text.trim()) return $('#prompt').focus()
  if (status[chosen] === 'ready') return say('A demonstração termina antes de enviar.')
  connect()
}
document.addEventListener('change', ({ target }) => {
  if (Object.values(demo).includes(target)) return reset()
  if (target.name === 'agent') chosen = target.value
  if (target.name === 'mode') {
    askFirst = target.value === 'true'
    $('#mode').textContent = modes[askFirst]
  }
  if (target.id === 'suggest') suggest = target.checked
})
// Esc on the dialog, before the browser closes it by itself.
dialog.addEventListener('cancel', event => { event.preventDefault(); goBack() })
document.addEventListener('keydown', event => {
  if (event.target.id === 'prompt' && event.key === 'Enter') {
    // Or the same Enter would press the button that gets the focus.
    event.preventDefault()
    return ask()
  }
  if (event.key !== 'Escape') return
  if (!tip.hidden) hideTip()
  if (dialog.open) { event.preventDefault(); goBack() }
  else if (settings) closeAll()
  else if (chat) { chat = false; render('chat') }
})

// The names of the buttons that have only a picture. It lives in the window while one is open, or it would stay behind.
const tip = document.createElement('div')
tip.className = 'tip'
tip.role = 'tooltip'
tip.hidden = true
let waiting
function hideTip() { clearTimeout(waiting); tip.hidden = true }
function showTip({ type, target }) {
  hideTip()
  const of = target.closest?.('[data-tip]')
  if (!of || type === 'focusin' && !of.matches(':focus-visible')) return
  waiting = setTimeout(() => {
    if (!of.isConnected) return
    ;(dialog.open ? dialog : document.body).append(tip)
    tip.textContent = of.dataset.tip
    tip.hidden = false
    const at = of.getBoundingClientRect()
    // The window clips what leaves it, so the name stays inside.
    const { left, right, bottom } = dialog.open ? dialog.getBoundingClientRect() : { left: 0, right: innerWidth, bottom: innerHeight }
    const x = Math.max(left + 6, Math.min(right - tip.offsetWidth - 6, at.left + (at.width - tip.offsetWidth) / 2))
    const y = at.bottom + tip.offsetHeight + 8 < bottom ? at.bottom + 6 : at.top - tip.offsetHeight - 6
    tip.style.left = x + 'px'
    tip.style.top = y + 'px'
  }, 250)
}
for (const name of ['pointerover', 'focusin']) document.addEventListener(name, showTip)
for (const name of ['pointerout', 'focusout', 'pointerdown', 'scroll']) document.addEventListener(name, hideTip, true)

for (const [key, value] of new URLSearchParams(location.hash.slice(1))) if (demo[key]) demo[key].value = value
reset()
