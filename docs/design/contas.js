// Reuse the settings prototype as a backdrop. Only account controls are live.
;(() => {
  const modal = $('#accounts'), example = $('#example')
  const scene = new URLSearchParams(location.search).get('scene') || 'list'
  example.value = scene
  example.onchange = () => location.search = '?scene=' + example.value
  const colors = { sky: 'Azul', lilac: 'Lilás', mint: 'Verde', peach: 'Laranja' }
  const programs = ['Claude Code', 'Codex']
  const ready = 'Conectada', login = 'Sem login', missing = 'Pasta não encontrada'
  const absent = 'Programa não instalado', waiting = 'Verificando…', failed = 'Erro na conexão'
  const problems = scene === 'issues'
  const accounts = [
    ['Pessoal', 'sky', '.claude', ready, true],
    ['Trabalho', 'lilac', '.claude_conta2', problems ? missing : ready],
    ['Estúdio', 'mint', '.codex', problems ? absent : login, true],
    ['Ensaios', 'peach', '.claude_ensaios', problems ? failed : ready, false, !problems],
  ].map(([name, color, path, state, standard, off], i) =>
    ({ name, color, path, state, standard, off, program: programs[Number(i === 2)] }))
  let active = accounts[0], back, opener
  if (problems) accounts.push({ ...active, standard: false, name: 'Banda', path: '.claude_banda', state: waiting })
  if (['alone', 'paused'].includes(scene)) accounts.splice(1, 1)
  let quota = ['chat', 'auto', 'alone', 'paused'].includes(scene)
  const automatic = ['auto', 'paused'].includes(scene)
  const warning = 'Trocar de conta recomeça a conversa e cancela o pedido em andamento. O que já entrou no projeto fica.'
  const escape = value => value.replaceAll('&', '&amp;').replaceAll('<', '&lt;').replaceAll('"', '&quot;')
  function action(parent, label, run, style = '', account) {
    const button = document.createElement('button')
    button.type = 'button'
    button.className = style
    button.textContent = label
    if (account) button.setAttribute('aria-label', label + ' · ' + account.name + ' · ' + account.program)
    button.onclick = run
    parent.append(button)
    return button
  }
  function close() {
    modal.close()
    opener?.focus()
  }
  function page(title, previous) {
    back = previous || close
    modal.innerHTML = '<header class="row"><h2 id="caption" tabindex="-1"></h2></header><div id="content"></div>'
    $('#caption').textContent = title
    action($('header', modal), '×', close, 'push icon').setAttribute('aria-label', 'Fechar')
    if (!modal.open) modal.showModal()
    modal.scrollTop = 0
    $('#caption').focus()
    return $('#content')
  }
  modal.oncancel = event => { event.preventDefault(); back() }
  document.addEventListener('keydown', event => {
    if (event.key === 'Escape') event.stopPropagation()
  }, true)
  let checking = false
  function use(account, resume = false) {
    active = account
    quota = false
    chosen = active.program === programs[0] ? 'claude' : 'codex'
    status[chosen] = 'ready'
    talked = false
    draw(resume)
    close()
    say(account.name + ' em uso. Conversa nova.')
  }
  function listAccounts(focus) {
    const body = page('Configurações · Contas da IA')
    body.innerHTML = `<p>A conta vale para todos os projetos deste computador.</p><p>${warning}</p>`
    let target
    for (const program of programs) {
      body.insertAdjacentHTML('beforeend', '<h3>' + program + '</h3>')
      for (const a of accounts.filter(item => item.program === program)) {
        const row = document.createElement('div')
        row.className = 'row entry'
        row.innerHTML = `<i class="account-color" style="--ink:var(--track-${a.color})"></i>
          <div class="identity"><strong>${escape(a.name)}</strong>${a.standard ? ' · Padrão' : ''}
          <small>${escape(a.path)}</small><small>${a.off ? 'Desligada' : 'Ligada'} · ${a.state}</small></div>
          <div class="row actions"></div>`
        body.append(row)
        const controls = $('.actions', row)
        if (a === active) controls.innerHTML = '<span class="current">✓ Em uso</span>'
        else if (!a.off && a.state === ready) action(controls, 'Usar', () => use(a), 'primary', a)
        if (!a.off && a.state !== ready && a.state !== waiting) {
          const label = a.state === missing ? 'Escolher pasta' : a.state === absent ? 'Instalar' : a.state === login ? 'Entrar' : 'Resolver'
          action(controls, label, () => a.state === missing ? edit(a) : guideAccount(a), '', a)
        }
        const editButton = action(controls, 'Editar', () => edit(a), 'quiet', a)
        if (a === focus) target = editButton
        if (a !== active) action(controls, a.off ? 'Ligar' : 'Desligar', () => {
          a.off = !a.off
          listAccounts(a)
        }, '', a)
      }
    }
    const footer = document.createElement('footer')
    footer.className = 'row'
    body.append(footer)
    action(footer, '+ Adicionar conta', () => edit(), 'primary')
    action(footer, 'Verificar de novo', () => {
      checking = true
      const pending = accounts.filter(a => !a.off)
      const states = pending.map(a => a.state)
      pending.forEach(a => a.state = waiting)
      listAccounts()
      setTimeout(() => {
        checking = false
        pending.forEach((a, i) => { if (a.state === waiting) a.state = states[i] === waiting ? ready : states[i] })
        if (modal.open && $('.entry', modal)) listAccounts()
      }, 900)
    }).disabled = checking
    target?.focus()
  }
  function edit(a) {
    const body = page(a ? 'Editar conta' : 'Adicionar conta', () => listAccounts(a))
    const locked = a && (a.standard || a === active)
    body.innerHTML = `<form>
      <label>Programa<select name="program" ${a ? 'disabled' : ''}>${programs.map(p => `<option ${a?.program === p ? 'selected' : ''}>${p}</option>`).join('')}</select></label>
      <label>Nome da conta<input type="text" name="nickname" placeholder="Ex. Banda" required></label>
      <fieldset class="row"><legend>Cor</legend>${Object.entries(colors).map(([key, label]) =>
        `<label><input type="radio" name="color" value="${key}" style="--ink:var(--track-${key})" ${key === (a?.color || 'mint') ? 'checked' : ''}>${label}</label>`).join('')}</fieldset>
      <label>Pasta da conta<small>É onde o programa guarda esta conta. Use uma pasta diferente para cada conta.</small>
      <input type="text" name="path" required ${locked ? 'readonly' : ''}></label>
      <small>${a?.standard ? 'A pasta padrão é fixa.' : locked ? 'Para mudar a pasta, use outra conta primeiro.' : 'Se ainda não tem uma pasta, escolha uma nova na janela que abrir.'}</small>
      <div id="browse"></div>
      <small>O deejAi guarda o caminho da pasta. Nunca lê, copia ou guarda seu login.</small>
      <div class="row" id="buttons"><button class="primary">${a ? 'Salvar' : 'Adicionar e conectar'}</button></div></form>`
    const form = $('form', body), fields = form.elements
    fields.nickname.value = a?.name || ''
    const suggestPath = () => {
      const base = fields.program.value === programs[0] ? '.claude_conta' : '.codex_conta'
      let n = 2
      while (accounts.some(item => item.path === base + n)) n++
      fields.path.value = base + n
    }
    if (a) fields.path.value = a.path
    else suggestPath()
    form.oninput = () => {
      fields.nickname.setCustomValidity('')
      fields.path.setCustomValidity('')
    }
    fields.program.onchange = suggestPath
    if (!locked) action($('#browse'), 'Escolher pasta…', () => {
      const picker = $('#browse')
      picker.replaceChildren()
      fields.path.setCustomValidity('')
      action(picker, 'Usar pasta de exemplo · .banda', () => { fields.path.value = '.banda' })
      action(picker, 'Nova pasta', suggestPath)
    })
    action($('#buttons'), 'Cancelar', back)
    if (a && !a.standard && a !== active) action($('#buttons'), 'Remover da lista', () => {
      const confirm = page('Remover ' + a.name + '?', () => edit(a))
      confirm.innerHTML = '<p>A conta sai só da lista. A pasta e o login ficam no computador.</p>'
      action(confirm, 'Cancelar', back)
      action(confirm, 'Remover da lista', () => { accounts.splice(accounts.indexOf(a), 1); listAccounts() }, 'remove')
    }, 'push remove')
    form.onsubmit = event => {
      event.preventDefault()
      const name = fields.nickname.value.trim(), path = fields.path.value.trim(), program = fields.program.value
      for (const [field, value, key] of [[fields.nickname, name, 'name'], [fields.path, path, 'path']]) {
        field.setCustomValidity(!value ? 'Preencha este campo.' : accounts.some(item => item !== a && item.program === program &&
          item[key].toLowerCase() === value.toLowerCase()) ? 'Já existe uma conta com esse ' + (key === 'name' ? 'nome.' : 'caminho.') : '')
        if (!field.reportValidity()) return
      }
      const account = a || {}
      if (!a || path !== a.path) account.state = login
      Object.assign(account, { program, name, path, color: fields.color.value })
      if (!a) accounts.push(account)
      if (a === active) draw()
      if (!account.off && account.state === login) guideAccount(account)
      else listAccounts(account)
    }
  }
  function guideAccount(a) {
    const body = page('Conectar ' + a.name, () => listAccounts(a))
    const install = a.state === absent
    body.innerHTML = `<p>${a.program} · ${escape(a.path)}</p>
      <h3>${install ? '1. Instalar' : '1. Instalado'} → 2. Entrar → 3. Pronto</h3>
      <p>${install ? 'Siga o guia de instalação e volte aqui.' : a.state === failed ? 'O programa não respondeu. Abra o programa e tente de novo.' :
        'Abra o programa nesta pasta. Quando o navegador abrir, escolha a conta certa e autorize a entrada. Depois volte aqui.'}</p>
      <p>Simulação. Nenhum programa será aberto.</p>`
    action(body, install ? 'Simular instalação' : 'Simular entrada', () => {
      a.state = install ? login : ready
      if (install) return guideAccount(a)
      body.innerHTML = '<h3>Tudo pronto</h3><p>' + warning + '</p>'
      action(body, automatic && quota ? 'Usar e ligar de novo' : 'Usar esta conta', () => use(a, automatic && quota), 'primary')
      action(body, 'Voltar à lista', back)
      $('#caption').focus()
    }, 'primary')
    action(body, 'Voltar', back)
  }
  let running = false
  function draw(resume = running) {
    running = resume
    render(null)
    for (const el of app.querySelectorAll('button,input,[tabindex]')) el.inert = true
    const gear = $('#gear')
    gear.inert = false
    gear.removeAttribute('data-action')
    gear.onclick = () => { opener = gear; listAccounts() }
    opener = action($('.status'), active.name, () => listAccounts(), 'account-name')
    if (automatic) $('.queue').insertAdjacentHTML('afterbegin', '<section class="auto-mode"><strong>Modo automático · ' +
      (running ? 'Ligado' : 'Parado') + '</strong></section>')
    if (!quota) return
    const next = accounts.find(a => a !== active && !a.off && a.state === ready)
    const notice = document.createElement('section')
    notice.className = 'notice'
    notice.innerHTML = `<strong>A cota de ${escape(active.name)} acabou.</strong><div>${warning}</div>`
    const host = $(automatic ? '.auto-mode' : '.talk')
    host.append(notice)
    action(notice, next ? 'Usar ' + next.name + (automatic ? ' e ligar de novo' : '') : 'Adicionar conta',
      () => next ? use(next, automatic) : edit(), automatic ? 'primary' : 'connect')
    host.scrollTop = host.scrollHeight
  }
  addEventListener('resize', () => draw())
  draw()
  if (scene === 'add') edit()
  else if (!quota) listAccounts()
})()
