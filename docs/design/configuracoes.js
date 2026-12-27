// Visual fixtures only. Nothing here looks for programs, runs commands or uses the network.
const $ = (selector, from = document) => from.querySelector(selector)
const app = $('#app'), picker = $('#picker'), dialog = $('#window'), live = $('#live')
const demo = { scene: $('#scene'), agent: $('#agent'), system: $('#system') }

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
  copy: 'M9 9h12v12H9zM5 15H3V3h12v2', out: 'M14 4h6v6M20 4L10 14M18 14v6H4V6h6', globe: 'M12 2a10 10 0 1 0 0 20a10 10 0 0 0 0-20M2 12h20M12 2c6 6 6 14 0 20c-6-6-6-14 0-20',
  below: 'M3 4h18v16H3zM3 14h18', beside: 'M3 4h18v16H3zM14 4v16', find: 'M10 3a7 7 0 1 0 0 14a7 7 0 0 0 0-14M15 15l6 6',
  plus: 'M12 5v14M5 12h14',
  wait: 'M12 2a10 10 0 1 0 0 20a10 10 0 0 0 0-20M12 6v6l4 2', tune: 'M3 6h10M17 6h4M15 4v4M3 12h4M11 12h10M9 10v4M3 18h10M17 18h4M15 16v4',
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
/** What both programs answered on 2026-12-27. The app must always ask, because the list depends on the account. */
const model = (id, name, more) => ({ id, name, ...more })
const old = { old: true }
const models = {
  claude: [model('opus', 'Opus 5.6', { usual: true }), model('sonnet', 'Sonnet 5.6'), model('fable', 'Fable 5.2'), model('haiku', 'Haiku 5.5'),
    model('claude-opus-5-5', 'Opus 5.5', old), model('claude-sonnet-5-5', 'Sonnet 5.5', old), model('claude-fable-5-1', 'Fable 5.1', old),
    model('claude-haiku-4-5', 'Haiku 4.5', { ...old, levels: 0 })],
  codex: [model('gpt-6.3-astra', 'GPT-6.3-Astra', { usual: true, level: 0 }), model('gpt-6.2-sol', 'GPT-6.2-Sol', { level: 0 }), model('gpt-6.1-terra', 'GPT-6.1 Terra', { level: 0 }),
    model('gpt-6-luna', 'GPT-6-Luna'), model('gpt-6.2-astra', 'GPT-6.2-Astra', { ...old, level: 0 }), model('gpt-6.1-sol', 'GPT-6.1-Sol', { ...old, level: 0 }),
    model('gpt-6-astra', 'GPT-6-Astra', { ...old, level: 0 }), model('gpt-6-sol', 'GPT-6-Sol', old)],
}
const levels = ['Baixo', 'Médio', 'Alto', 'Muito alto', 'Máximo']
const levelsOf = one => levels.slice(0, one.levels ?? levels.length)
const usualLevel = one => one.level ?? 1
const bars = at => `<span class="bars" aria-hidden="true">${levels.map((_, i) => `<i class="${i <= at ? 'on' : ''}" style="height:${4 + i * 2}px"></i>`).join('')}</span>`
const mark = agent => `<span class="badge" style="--ink:${agents[agent].ink}">${icon(agents[agent].mark)}</span>`

let status, chosen, askFirst, suggest, tuning, chat, settings, guide, origin, missed, text, picked, effort, list, place, size, talked, timers = []
const later = (run, wait) => timers.push(setTimeout(run, wait))
const say = message => { live.textContent = live.textContent === message ? message + '\u00a0' : message }
const other = agent => agent === 'claude' ? 'codex' : 'claude'

function agentRow(agent) {
  const now = status[agent], [key, label, tone] = states[now], { name } = agents[agent]
  const act = { missing: 'Instalar', login: 'Entrar', outdated: 'Resolver', error: 'Resolver' }[now]
  return `<li class="agent">${mark(agent)}<span><strong>${name}</strong>
    <span class="state ${tone}">${icon(key, now === 'checking' ? 'spin' : '')}${label}</span></span>
    ${act ? `<button data-action="guide" data-agent="${agent}" aria-label="${act} ${name}">${act}</button>` : ''}</li>`
}
function settingsBody() {
  const busy = Object.values(status).includes('checking')
  return `<div class="body"><section class="group" aria-labelledby="ai"><div class="row"><h3 id="ai">Assistente IA</h3>
    <button class="icon push" id="again" data-action="checkAll" aria-label="Verificar de novo" data-tip="Verificar de novo" aria-busy="${busy}">${icon('refresh', busy ? 'spin' : '')}</button></div>
    <ul class="cards">${agentRow('claude')}${agentRow('codex')}</ul></section></div>`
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
  const { agent, step, busy = false } = guide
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
  const songs = [['Seda Lunar', 'Caio Luz', '04:12', 75], ['Bonde de Sal', 'Sol Prado', '03:18', 115], ['Névoa de Anil', 'Lia Vale', '03:56', 240],
    ['Cais de Vidro', 'Caio Luz', '04:06', 220], ['Vento de Cetim', 'Sol Prado', '04:12', 280], ['Chuva de Cobre', 'Lia Vale', '03:44', 40]]
  return `<div class="sala"><header class="room-header"><div class="brand">${icon('brand')}<span>deej<b>Ai</b></span></div><h1 class="title">Sala</h1>
    <div class="icons">${still('file')}${still('folder')}${still('save')}</div><span class="soft name">Projeto novo</span>
    <div class="icons push">${still('undo')}${still('redo')}${button('settings', 'gear', 'Configurações', '', `id="gear" aria-expanded="${settings}"`)}</div></header>
    <section class="panel player" aria-label="Tocando agora"><div class="now"><small>Tocando agora</small><h2 class="title name">Luz de Baunilha</h2><small>Lia Vale</small></div>
      <div class="controls">${still('back')}<span class="round off" aria-hidden="true">${icon('pause')}</span>${still('next')}</div>
      <div class="next"><small>A seguir</small><h2 class="title name">Seda Lunar</h2><small>Caio Luz</small></div>
      <div class="progress accent" aria-hidden="true"><span class="bar"><i></i></span></div></section>
    <main class="queue"><div class="row"><h2 class="title">Fila · ${songs.length}</h2><small>Ordem automática</small>
      <button class="push" id="suggest" data-action="suggest">${suggest ? 'Desligar' : 'Ativar'} sugestões</button></div>
      <ol class="songs">${songs.map(([name, artist, time, hue]) =>
      `<li style="--ink:oklch(var(--song-lightness) var(--song-strength) ${hue})"><i></i><span class="grow"><strong>${name}</strong> <small>${artist}</small></span><small class="number">${time}</small></li>`).join('')}</ol></main>
    </div>${dock()}`
}

/** The Sala keeps at least 560 px, which is close to the smallest it was drawn for. */
const least = { side: 340, bottom: 190 }, usual = { side: 400, bottom: 300 }
const most = where => where === 'side' ? innerWidth - 560 : Math.max(least.bottom, app.clientHeight - 280)
const fitsBeside = () => most('side') >= least.side
const placeNow = () => place === 'side' && fitsBeside() ? 'side' : 'bottom'
const sizeNow = where => Math.round(Math.max(least[where], Math.min(most(where), size[where])))
const chosenModel = agent => models[agent].find(one => one.id === picked[agent])
const levelNow = one => effort[one.id] ?? usualLevel(one)

function talk() {
  if (!talked) return ''
  return `<div class="asked"><b aria-hidden="true">&gt;</b><span>Alongue a troca <b>@Luz de Baunilha → Seda Lunar</b> e coloque <b>@Névoa de Anil</b> em segundo.</span></div>
    <p><span class="accent-cli" aria-hidden="true">●</span>Alonguei a troca e subi Névoa de Anil.</p>
    <p>${icon('done', 'success')}Mudança feita</p>
    <ul><li>Luz de Baunilha → Seda Lunar <span class="soft">16 segundos →</span> <b>24 segundos</b></li><li>Névoa de Anil <span class="soft">3º lugar →</span> <b>2º lugar</b></li></ul>
    <small>Você vai ouvir na próxima troca.</small>`
}
function modelButton() {
  const ready = status[chosen] === 'ready', one = ready && chosenModel(chosen), some = ready && levelsOf(one).length
  const name = ready ? `Modelo: ${one.name}${some ? ', esforço ' + levels[levelNow(one)].toLowerCase() : ''}` : 'Escolher modelo'
  return `<button class="model" id="model" data-action="models" aria-haspopup="dialog" aria-expanded="${!!list}" aria-label="${name}" data-tip="Modelo e esforço">
    ${ready ? `<span style="color:${agents[chosen].ink};display:flex">${icon(agents[chosen].mark)}</span>${one.name}${some ? `<span class="strength">${levels[levelNow(one)]}</span>` : ''}` : icon('spark') + 'Escolher modelo'}${icon('down')}</button>`
}
function dock() {
  const ready = status[chosen] === 'ready', where = placeNow()
  const move = where === 'side' ? button('move', 'below', 'Pôr o chat embaixo')
    : button('move', 'beside', fitsBeside() ? 'Pôr o chat ao lado' : 'Pôr o chat ao lado · Alargue a janela para caber', '', fitsBeside() ? '' : 'aria-disabled="true"')
  return `<footer class="dock ${chat ? 'open' : ''}" aria-label="Assistente IA">
    ${chat ? `<div class="edge-grip" id="grip" role="separator" tabindex="0" aria-label="Tamanho do chat" aria-orientation="${where === 'side' ? 'vertical' : 'horizontal'}"
      aria-valuemin="${least[where]}" aria-valuemax="${most(where)}" aria-valuenow="${sizeNow(where)}" data-tip="Arraste para mudar o tamanho · Dois cliques voltam ao padrão"></div>` : ''}
    <div class="dockbar"><button data-action="chat" id="chat" aria-expanded="${chat}">${icon('cli', 'accent-cli')}Assistente IA${icon(chat ? 'down' : 'up')}</button>
      ${!chat && ready ? `<small>${chosenModel(chosen).name}</small>` : ''}
      ${chat ? `<span class="push"></span>${talked ? button('fresh', 'plus', 'Conversa nova') : ''}${ready ? button('tune', 'tune', 'Configurar', '', `id="tune" aria-expanded="${tuning}"`) : ''}${move}` : ''}</div>
    ${chat && ready && tuning ? `<div class="options"><label>Mudanças <select id="mode"><option value="false">Aplicar direto</option><option value="true" ${askFirst ? 'selected' : ''}>Aprovar antes</option></select></label></div>` : ''}
    ${chat ? `<div class="talk" role="group" aria-label="Conversa" ${talked ? 'tabindex="0"' : ''}>${ready ? talk() : `<div class="invite">Conecte uma IA para conversar.
        <button class="connect" data-action="connect" id="connect">${icon('key')}Conectar</button></div>`}</div>
      <div class="prompt"><b aria-hidden="true">&gt;</b><input id="prompt" aria-label="Pedido" autocomplete="off" placeholder="Peça uma mudança · @ para citar">
        ${button('ask', 'send', 'Enviar pedido')}</div>
      <div class="status">${modelButton()}${ready ? `<span>${askFirst ? '⏸ aprovar antes' : '▸ aplicar direto'}</span>` : ''}<span class="hint">@ citar · Enter enviar · Esc fechar</span></div>` : ''}</footer>`
}

/** The agent in the rail, or everything that is ready while there is a search. */
function options() {
  const fold = value => value.toLowerCase().normalize('NFD').replace(/\p{M}/gu, '')
  const words = fold(list.query).split(/\s+/).filter(Boolean)
  const all = (words.length ? Object.keys(models).filter(id => status[id] === 'ready') : [list.tab]).flatMap(agent => models[agent].map(one => ({ ...one, agent })))
  if (words.length) return all.filter(one => words.every(word => fold(one.name + ' ' + agents[one.agent].name).includes(word)))
  const rows = all.filter(one => list.older || !one.old || one.id === picked[one.agent] && one.agent === chosen)
  return [...rows, { more: true, id: 'more', name: list.older ? 'Mostrar menos' : 'Mostrar antigos' }]
}
const isChosen = one => one.agent === chosen && one.id === picked[one.agent]
function vacant(agent) {
  const now = status[agent], [key, label, tone] = states[now], { name } = agents[agent]
  const act = { missing: 'Instalar', login: 'Entrar', outdated: 'Resolver', error: 'Resolver' }[now]
  return `<div class="vacant">${mark(agent)}<strong>${name}</strong><span class="state ${tone}">${icon(key, now === 'checking' ? 'spin' : '')}${label}</span>
    ${act ? `<button class="primary" id="fix" data-action="fix" data-agent="${agent}">${act}</button>` : ''}</div>`
}
function listBody() {
  const away = !list.query && status[list.tab] !== 'ready', rows = away ? [] : options()
  list.at = Math.max(0, Math.min(list.at, rows.length - 1))
  const one = status[chosen] === 'ready' ? chosenModel(chosen) : undefined
  // The levels belong to the chosen model, so they leave while another agent is in sight.
  const levelled = one && (list.query || list.tab === chosen) ? levelsOf(one) : undefined
  const warn = talked && !away && !list.query && list.tab !== chosen
  return `<div class="columns ${away ? 'vague' : ''}">
    <div class="rail" role="toolbar" aria-label="IA" aria-orientation="vertical">${Object.keys(agents).map(id => {
      const ready = status[id] === 'ready', here = !list.query && list.tab === id
      return `<button data-action="tab" data-agent="${id}" id="tab-${id}" class="${ready ? '' : 'away'}" style="--ink:${agents[id].ink}" aria-pressed="${here}" tabindex="${id === list.tab ? 0 : -1}"
        aria-label="${agents[id].name}${ready ? '' : ', ' + states[status[id]][1]}" data-tip="${agents[id].name}${ready ? '' : ' · ' + states[status[id]][1]}">${icon(agents[id].mark)}${ready ? '' : icon(states[status[id]][0], 'flag')}</button>`
    }).join('')}</div>
    <div class="found"><label class="find">${icon('find')}<input id="find" role="combobox" aria-label="Buscar modelo" aria-expanded="true" aria-controls="models" autocomplete="off" placeholder="Buscar modelo"
        ${rows.length ? `aria-activedescendant="row${list.at}"` : ''}></label>
      ${away ? vacant(list.tab) : `<div class="models" id="models" role="listbox" aria-label="Modelos">${rows.map((row, i) => row.more
        ? `<div class="option more ${i === list.at ? 'at' : ''}" id="row${i}" role="option" aria-selected="false" data-action="row" data-row="${i}">${icon(list.older ? 'up' : 'down')}${row.name}</div>`
        : `<div class="option ${i === list.at ? 'at' : ''}" id="row${i}" role="option" aria-selected="${isChosen(row)}" data-action="row" data-row="${i}" style="--ink:${agents[row.agent].ink}">
          ${icon(agents[row.agent].mark)}<span>${row.name}</span><span class="spoken">, ${agents[row.agent].name}</span>${row.usual ? '<small>Padrão</small>' : ''}${isChosen(row) ? icon('done', 'chosen') : ''}</div>`).join('')
        || '<p class="vacant soft">Nenhum modelo encontrado.</p>'}</div>`}</div>
    ${away ? '' : `<div class="effort">${levelled ? `<small id="effort">Esforço<strong>${one.name}</strong></small>${levelled.length ? `<div role="radiogroup" aria-labelledby="effort">${levelled.map((name, i) => {
      const on = i === levelNow(one)
      return `<button role="radio" data-action="level" data-level="${i}" id="level${i}" aria-checked="${on}" tabindex="${on ? 0 : -1}">${bars(i)}${name}${on ? icon('done') : ''}</button>`
    }).join('')}</div>` : '<p class="soft" style="padding:4px 8px">Este modelo não tem níveis.</p>'}` : ''}</div>`}
  </div>${warn ? '<div class="under">Trocar de agente começa uma conversa nova.</div>'
    : levelled?.length ? '<div class="under">Mais esforço pensa melhor, demora mais e gasta mais da sua cota.</div>' : ''}`
}
function drawList(focus = 'find', entering) {
  const button = $('#model')
  if (!button) list = undefined
  picker.hidden = !list
  button?.setAttribute('aria-expanded', !!list)
  if (!list) return
  hideTip()
  const scroll = $('.models', picker)?.scrollTop ?? 0
  picker.classList.toggle('enter', !!entering)
  picker.innerHTML = listBody()
  const find = $('#find'), rows = $('.models', picker)
  find.value = list.query
  find.oninput = () => { list.query = find.value; list.at = 0; drawList() }
  const at = button.getBoundingClientRect()
  picker.style.left = Math.max(8, Math.min(at.left, innerWidth - picker.offsetWidth - 8)) + 'px'
  picker.style.top = Math.max(8, at.top - picker.offsetHeight - 6) + 'px'
  if (rows) rows.scrollTop = scroll
  $('.at', picker)?.scrollIntoView({ block: 'nearest' })
  document.getElementById(focus)?.focus()
}
function openList(tab = chosen ?? 'claude', query = '') {
  list = { tab, query, older: false, at: 0 }
  list.at = Math.max(0, options().findIndex(isChosen))
  drawList('find', true)
}
function closeList(focus = 'model') {
  list = undefined
  drawList()
  if (focus) document.getElementById(focus)?.focus()
}
function pickRow(row) {
  if (row.more) { list.older = !list.older; return drawList() }
  if (row.agent !== chosen) talked = false
  chosen = row.agent
  picked[chosen] = row.id
  list.tab = chosen
  render(null)
  // As in T3 Code, the list stays open and the focus goes to the levels of the new model.
  drawList(levelsOf(row).length ? 'level' + levelNow(row) : 'find')
  say('Modelo: ' + row.name)
}
function pickerKeys(event) {
  const { key, target } = event, find = target.id === 'find'
  const step = { ArrowDown: 1, ArrowUp: -1 }[key]
  const go = id => { event.preventDefault(); document.getElementById(id)?.focus() }
  if (find) {
    const rows = !list.query && status[list.tab] !== 'ready' ? [] : options()
    if (step && rows.length) { event.preventDefault(); list.at = (list.at + step + rows.length) % rows.length; return drawList() }
    if (key === 'Enter') { event.preventDefault(); return rows.length ? pickRow(rows[list.at]) : $('#fix')?.click() }
    if (key === 'ArrowLeft' && !target.value) return go('tab-' + list.tab)
    if (key === 'ArrowRight' && target.selectionStart === target.value.length && $('[role=radio][tabindex="0"]', picker)) return go($('[role=radio][tabindex="0"]', picker).id)
  } else if (target.closest('.rail')) {
    if (step) { event.preventDefault(); list.tab = other(list.tab); list.query = ''; list.at = 0; return drawList('tab-' + list.tab) }
    if (key === 'ArrowRight') return go('find')
  } else if (target.role === 'radio') {
    const all = [...target.parentNode.children], next = all[(all.indexOf(target) + step + all.length) % all.length]
    if (step) { event.preventDefault(); return next.click() }
    if (key === 'ArrowLeft') return go('find')
  }
  if (key === 'Tab') {
    // The keys stay in the list until Esc.
    const stops = [...picker.querySelectorAll('button:not([tabindex="-1"]), input')], at = stops.indexOf(target)
    event.preventDefault()
    stops[(at + (event.shiftKey ? -1 : 1) + stops.length) % stops.length].focus()
  }
}

function resize(to, where = placeNow()) {
  size[where] = Math.max(least[where], Math.min(most(where), to))
  app.style.setProperty(where === 'side' ? '--wide' : '--tall', size[where] + 'px')
  $('#grip').setAttribute('aria-valuenow', Math.round(size[where]))
}
document.addEventListener('pointerdown', event => {
  if (list && !picker.contains(event.target) && !event.target.closest('#model')) closeList(null)
  const grip = event.target.closest('#grip')
  if (!grip) return
  const side = placeNow() === 'side', start = side ? event.clientX : event.clientY, from = sizeNow(placeNow())
  grip.setPointerCapture(event.pointerId)
  grip.classList.add('held')
  grip.onpointermove = ({ clientX, clientY }) => resize(from + start - (side ? clientX : clientY))
  grip.onpointerup = grip.onpointercancel = () => { grip.onpointermove = null; grip.classList.remove('held') }
})
document.addEventListener('dblclick', ({ target }) => { if (target.closest('#grip')) resize(usual[placeNow()]) })
addEventListener('resize', () => { render(); drawList(document.activeElement.id) })

function render(focus) {
  const kept = focus ?? document.activeElement?.id
  if (settings || guide) { list = undefined; picker.hidden = true }
  const scroll = $('.body', dialog)?.scrollTop ?? 0
  const read = $('.talk')?.scrollTop ?? 0, where = placeNow()
  app.className = where === 'side' && chat ? 'side' : ''
  app.innerHTML = room()
  app.style.setProperty('--wide', sizeNow('side') + 'px')
  app.style.setProperty('--tall', sizeNow('bottom') + 'px')
  if (chat) $('.talk').scrollTop = read
  if (chat) {
    $('#prompt').value = text
    $('#prompt').oninput = event => { text = event.target.value }
  }
  const inWindow = guide || settings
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
  if (kept && focus !== null) (document.getElementById(kept) ?? (inWindow ? $('#check, button', dialog) : null))?.focus()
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
function openSettings() {
  settings = true
  guide = undefined
  render()
  ;($('.agent button', dialog) ?? $('#again')).focus()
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
  if (guide?.from === 'settings') return openSettings()
  closeAll()
}
/** `alone`: the person came back from the Terminal. If nothing changed yet, it stays quiet and the focus stays. */
function check(alone) {
  const { agent, step } = guide
  if (guide.busy) return
  guide.busy = true
  missed = false
  render(alone ? undefined : 'check')
  if (!alone) say('Verificando…')
  later(() => {
    guide.busy = false
    if (guide.fails) {
      guide.fails = false
      if (alone) return render()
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
  if (guide) guide.copied = true
  node.innerHTML = icon('done') + 'Copiado'
  node.classList.add('copied')
  say('Comando copiado.')
  setTimeout(() => {
    node.innerHTML = icon('copy') + 'Copiar'
    node.classList.remove('copied')
  }, 2000)
}

const fixtures = {
  bottom: { claude: 'ready', codex: 'ready', chosen: 'claude', chat: true, talked: true }, side: { claude: 'ready', codex: 'ready', chosen: 'claude', chat: true, talked: true, place: 'side' },
  models: { claude: 'ready', codex: 'ready', chosen: 'claude', chat: true, talked: true, list: ['claude'] },
  search: { claude: 'ready', codex: 'ready', chosen: 'claude', chat: true, talked: true, list: ['claude', 'as'] },
  modelsMissing: { claude: 'ready', chosen: 'claude', chat: true, talked: true, list: ['codex'] },
  modelsLocked: { claude: 'ready', codex: 'locked', chosen: 'claude', chat: true, talked: true, list: ['codex'] },
  modelsSide: { claude: 'ready', codex: 'ready', chosen: 'claude', chat: true, talked: true, place: 'side', list: ['claude'] },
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
  tuning = false
  chat = scene.chat ?? !!scene.step
  text = scene.text ?? ''
  picked = { claude: 'opus', codex: 'gpt-6.3-astra' }
  effort = {}
  list = undefined
  picker.hidden = true
  place = scene.place ?? 'bottom'
  size = { ...usual }
  talked = !!scene.talked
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
  if (scene.list) openList(...scene.list)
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
    case 'suggest': suggest = !suggest; return render('suggest')
    case 'tune': tuning = !tuning; return render(tuning ? 'mode' : 'tune')
    case 'fresh': talked = false; render('prompt'); return say('Conversa nova.')
    case 'move':
      if (node.ariaDisabled === 'true') return
      place = placeNow() === 'side' ? 'bottom' : 'side'
      render('prompt')
      return say(place === 'side' ? 'Chat ao lado.' : 'Chat embaixo.')
    case 'models': return list ? closeList() : openList()
    case 'tab': list.tab = agent; list.query = ''; list.at = 0; return drawList('tab-' + agent)
    case 'row': return pickRow(options()[node.dataset.row])
    case 'level': {
      const one = chosenModel(chosen)
      effort[one.id] = Number(node.dataset.level)
      render(null)
      drawList(node.id)
      return say('Esforço: ' + levels[effort[one.id]])
    }
    case 'fix': closeList(null); return openGuide(agent, 'chat')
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
  if (target.id === 'mode') {
    askFirst = target.value === 'true'
    render('mode')
  }
})
// Esc on the dialog, before the browser closes it by itself.
dialog.addEventListener('cancel', event => { event.preventDefault(); goBack() })
document.addEventListener('keydown', event => {
  if (event.target.id === 'prompt' && event.key === 'Enter') {
    // Or the same Enter would press the button that gets the focus.
    event.preventDefault()
    return ask()
  }
  if (event.target.id === 'grip') {
    const side = placeNow() === 'side', grow = { [side ? 'ArrowLeft' : 'ArrowUp']: 16, [side ? 'ArrowRight' : 'ArrowDown']: -16 }[event.key]
    const to = event.key === 'Home' ? least[placeNow()] : event.key === 'End' ? most(placeNow()) : event.key === 'Enter' ? usual[placeNow()] : grow && size[placeNow()] + grow
    if (to) { event.preventDefault(); return resize(to) }
  }
  if (list && picker.contains(event.target) && event.key !== 'Escape') return pickerKeys(event)
  if (event.key !== 'Escape') return
  if (!tip.hidden) hideTip()
  if (list) return closeList()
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
// In the app every return with the guide open checks. Here only after "Copiar", or a scene would leave by itself.
addEventListener('focus', () => { if (guide?.copied) check(true) })
for (const name of ['pointerover', 'focusin']) document.addEventListener(name, showTip)
for (const name of ['pointerout', 'focusout', 'pointerdown', 'scroll']) document.addEventListener(name, hideTip, true)

for (const [key, value] of new URLSearchParams(location.hash.slice(1))) if (demo[key]) demo[key].value = value
reset()
