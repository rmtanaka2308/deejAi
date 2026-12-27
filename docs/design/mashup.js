// Visual fixtures only. The player, download and job clocks never open files or use the network.
const $ = selector => document.querySelector(selector)
const scene = $('#scene'), app = $('#app'), dialog = $('dialog'), tip = $('#tip')
const paths = {
  file:'M14 2H4v12M14 2l6 6v14h-7M14 2v6h6M10 18v-7l4 2M10 18a3 3 0 1 1-6 0a3 3 0 1 1 6 0',
  folder:'M3 20V5h7l3 3h7v3M3 20l4-9h15l-4 9z', save:'M4 3h13l4 4v14H3V3zM8 3v6h8V3M8 21v-8h8v8',
  undo:'M4 8h10a6 6 0 0 1 0 12h-3M9 3L4 8l5 5', redo:'M20 8H10a6 6 0 0 0 0 12h3M15 3l5 5-5 5',
  play:'M6 4l13 8-13 8z', pause:'M6 4h4v16H6zM14 4h4v16h-4z',
  next:'M5 5l11 7-11 7zM19 5v14', back:'M19 5L8 12l11 7zM5 5v14',
  shuffle:'M2 6c10 0 9 12 19 12m-4-4 4 4-4 4M2 18q4 0 7-4m5-6q2-2 7-2m-4-4 4 4-4 4',
  volume:'M3 9h4l5-5v16l-5-5H3zM16 8q4 4 0 8M19 5q7 7 0 14',
  bin:'M3 6h18M9 6V3h6v3M6 6l1 15h10l1-15M10 10v7m4-7v7',
  music:'M10 17V4l6 3M10 17a3 3 0 1 1-6 0a3 3 0 1 1 6 0M14 14h8m-4-4v8',
  add:'M2 6h8l2 2h10v12H2zM9 14h6m-3-3v6',
  mix:'M2 8l10-5 10 5-10 5zM2 12l10 5 10-5M2 16l10 5 10-5',
  voice:'M9 5a3 3 0 0 1 6 0v6a3 3 0 0 1-6 0zM5 10v1a7 7 0 0 0 14 0v-1M12 18v4M8 22h8',
  base:'M2 10v4M6 6v12M10 2v20M14 8v8M18 5v14M22 10v4',
  swap:'M3 7h17l-4-4M21 17H4l4 4', close:'M6 6l12 12M6 18L18 6', done:'M4 12l5 5L20 6',
  open:'M5 9l7 7 7-7', up:'M5 15l7-7 7 7', left:'M20 12H4l7-7M4 12l7 7',
  cli:'M3 4l8 8-8 8M13 20h8', send:'M12 21V3l-8 8m8-8 8 8', warn:'M12 3L2 21h20zM12 10v4m0 3v.2',
  smooth:'M2 5c10 0 10 14 20 14M2 19c10 0 10-14 20-14', bass:'M2 6q3-6 7 0t6 0t7 0M3 14h7v7H3zM14 14h7v7h-7z',
  rise:'M2 4q4 0 6 5M4 20h17V5z', cut:'M3 6h5v12H3zM12 2v20M16 6h5v12h-5z',
  stems:'M2 5h5m4 0h11M2 12h8m4 0h8M2 19h11m4 0h5M7 3v4m3 3v4m3 3v4',
  wait:'M2 5h9M2 12h9M2 19h9M16 6v12m5-12v12'
}
const icon = key => `<svg aria-hidden="true" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linejoin="round" stroke-linecap="round" class="${key==='shuffle'?'outline':''}"><path d="${paths[key]}"/></svg>`
const tool = (key, name) => `<span class="tool" role="img" aria-label="${name}" data-tip="${name}">${icon(key)}</span>`
function button(action, key, name, style='icon', attrs='') {
  return `<button data-action="${action}" class="${style}" aria-label="${name}" data-tip="${name}" ${attrs}>${icon(key)}</button>`
}
const track = (name, hue, time) => ({id:crypto.randomUUID(), name, hue, time})
const glow = track('Luz de Baunilha', 310, '03:28'), pier = track('Cais de Vidro', 220, '04:06')
const silk = track('Seda Lunar', 75, '03:42'), wind = track('Vento de Cetim', 280, '04:12')
const tram = track('Bonde de Sal', 115, '03:18'), mist = track('Névoa de Anil', 240, '03:56')
const songs = [glow, pier, silk, wind, tram, mist]
const pairs = [
  [glow, pier, 'Mesmo ritmo e tom. A voz fica bem clara.', 98],
  [silk, wind, 'A base deixa espaço para a voz.', 94],
  [mist, tram, 'Basta acelerar um pouco a voz.', 91],
  [wind, pier, 'O tom combina se a voz subir um pouco.', 87],
]
const ink = song => `--ink:oklch(var(--song-lightness) var(--song-strength) ${song.hue})`
const clock = n => '00:' + String(Math.floor(n)).padStart(2,'0')
let layout = 'A', open, selected, voice, base, playing, elapsed, paused, job, consent, prepared, progress
let drafts, waiting, forTransition, applied, history, future, edit, kind, duration, late, chat, references, text, timer
const pairName = () => `Voz de ${voice.name} sobre a base de ${base.name}`
const jobName = () => forTransition ? forTransition.from+' → '+forTransition.to.name : pairName()
const ready = () => prepared.has(voice.id) && prepared.has(base.id)
const busy = () => ['working','download'].includes(job)
function choose(i) {
  drafts = []
  selected = i
  ;[voice, base] = pairs[i]
  playing = false
  elapsed = 0
}
function reset() {
  if (dialog.open) dialog.close()
  const view = scene.value
  clearInterval(timer)
  choose(0)
  open = ['mix','manual','license'].includes(view)
  if (view==='manual') base = tram
  waiting = true
  forTransition = false
  job = ['download','working','ready','error','cancelled'].includes(view) ? view : ''
  consent = !['room','license','download'].includes(view)
  prepared = new Set(['room','license','download','working','error','cancelled'].includes(view) ? [] : songs.map(s=>s.id))
  progress = 42
  paused = false
  applied = {mix:null, transition:null}
  history = []
  future = []
  edit = ['edit','late'].includes(view) ? pier : null
  kind = 'stems'
  duration = 8
  late = view==='late'
  chat = view==='chat'
  references = chat ? [{song:glow, part:'voice'}] : []
  text = chat ? 'Combine com @instrumental' : ''
  if (view==='mix') elapsed = 8
  render(chat ? 'prompt' : '')
  if (!chat) window.scrollTo(0,0)
  if (view==='license') ask()
  if (busy()) runJob()
}
function player() {
  const bars = Array.from({length:90}, (_,i)=>`<i style="height:${Math.round(34+14*Math.sin(i*.35)+12*Math.cos(i*.64)+9*Math.cos(i*7))}%"></i>`).join('')
  return `<section class="panel player" aria-label="Reprodução">
    <div class="spectrum" aria-hidden="true">${paused?'':bars}</div>
    <div class="now"><h2 class="display">Chuva de Cobre</h2><small>120 BPM</small></div>
    <div class="controls"><div class="before">${tool('shuffle','Aleatório')}${tool('back','Voltar ao começo')}</div>
      ${button('room',paused?'play':'pause',paused?'Tocar a Sala':'Pausar a Sala','round primary')}${tool('next','Próxima')}</div>
    <div class="next"><small>A seguir</small><p class="title">${glow.name}</p></div>
    <div class="progress"><span class="number">01:16</span><div class="bar" style="color:var(--track-sky)"><i style="width:33%"></i></div>
      <span class="number">03:48</span><span class="edge"></span>${tool('volume','Volume')}</div>
  </section>`
}
function queue() {
  const entries = applied.mix ? [...songs, applied.mix] : songs
  return `<div class="songs"><ol>${entries.map((s,i)=>{
    const type = applied.transition?.song===s ? applied.transition.label : i%2?'suave · 8 s':'graves · 8 s'
    return `<li class="line row">${tool(i<songs.length?'play':'mix',i<songs.length?'Tocar agora':'Mashup')}
      <span class="number">0${i+1}</span><strong class="name grow">${s.name}</strong>
      ${i<songs.length?`<button data-action="transition" data-id="${s.id}" aria-expanded="${edit===s}">Transição · ${type}</button>`:''}
      <span class="number accent">${s.time}</span>${tool('bin','Remover')}</li>`
  }).join('')}</ol></div>`
}
// Both lanes share the same time scale. Gaps in the top lane mark breaths.
function wave(song, vocal) {
  const bars = Array.from({length:384}, (_,i)=>{
    const t = i + song.hue
    const phrase = Math.max(.04, .55+.42*Math.sin(t*.12)+.26*Math.cos(t*.29))
    const pulse = .4+.55*Math.exp(-(i%8)*.35)+.08*Math.sin(t*.07)
    const h = Math.min(47,1+Math.round((vocal?phrase:pulse)*(32+10*Math.sin(t*74)+6*Math.sin(t*5))))
    return `M${i*3} ${50-h}v${h*2}`
  }).join('')
  return `<svg aria-hidden="true" class="wave" viewBox="0 0 1152 100" preserveAspectRatio="none" style="${ink(song)}"><path stroke="currentColor" stroke-width="2" d="${bars}"/></svg>`
}
function waves() {
  return `<div class="waves" style="--point:${elapsed/24*100}%">${wave(voice,true)}${wave(base,false)}
    <input aria-label="Posição na prévia de 24 segundos" type="range" min="0" max="24" value="${elapsed}" id="seek"></div>`
}
function part(song, role, editable, large=false) {
  const name = role==='voice'?'Voz':'Base'
  const label = `${icon(role)}${large||editable?`<span>${name}</span>`:''}`
  const options = songs.map(s=>`<option value="${s.id}" ${song===s?'selected':''} ${(role==='voice'?base:voice)===s?'disabled':''}>${s.name}</option>`).join('')
  return `<div class="part" style="${ink(song)}">${editable?
    `<label for="${role}" data-tip="${name}">${label}</label><select aria-label="Escolher ${name.toLowerCase()}" id="${role}">${options}</select>`:
    `<span class="row" data-tip="${name}">${label}<span class="spoken">${name} de </span></span><strong class="name">${song.name}</strong>`}</div>`
}
function listen(large) {
  const play = playing?'Pausar prévia':ready()?'Ouvir prévia de 24 segundos':'Separar para ouvir a prévia'
  return `<div class="listen row">
    ${large?button('swap','swap','Inverter voz e base','icon swap'):''}
    ${drafts.length?button('restore','undo','Desfazer troca de voz ou base'):''}
    ${large?'':waves()}
    ${button('preview',playing?'pause':'play',play,'primary preview play',busy()?'aria-disabled="true"':'')}
    <span class="number" id="clock">${clock(elapsed)} / 00:24</span>
    ${!ready()?`<small>${busy()?'Preparando a prévia…':'Separe as músicas para ouvir.'}</small>`:''}
    <button class="primary" data-action="accept" ${ready()?'':'aria-disabled="true"'}>${icon('done')}Aceitar mashup</button>
  </div>`
}
function mashup() {
  const large = layout==='B'
  const match = pairs.find(([v,b])=>v===voice && b===base)
  return `<section class="panel mix" aria-label="Mashup">
    <div class="row">${large?button('mix','left','Voltar à fila'):icon('mix')}
      <h2 class="title">Mashup <small>Voz de uma música sobre a base de outra</small></h2>
      ${large?'':button('mix','close','Fechar mashup','icon push')}</div>
    ${large?`<div class="deck"><div class="stack">${part(voice,'voice',true,true)}${part(base,'base',true,true)}</div>
      ${waves()}<small class="times number" aria-hidden="true">${[0,6,12,18,24].map(t=>`<span>${clock(t)}</span>`).join('')}</small></div>
      ${listen(true)}`:''}
    <div class="row"><strong>Sugestões</strong><small>· Prévia de 24 s</small><small class="push">Afinidade</small></div>
    <div class="${large?'strip':'list'}">${pairs.map(([v,b,why,score],i)=>{
      const expanded = !large && selected===i
      const current = expanded || (large && pairs[i]===match)
      const reason = expanded&&!match?'Escolha manual':expanded?match[2]:why
      return `<div class="pair ${current?'selected':''}">
        ${expanded?button('swap','swap','Inverter voz e base','icon swap'):button('sample',current&&playing?'pause':'play',`${current&&playing?'Pausar':'Ouvir'} · ${v.name+' sobre '+b.name} · 24 s`,'icon play',`data-pair="${i}"`)}
        ${part(expanded?voice:v,'voice',expanded)}${part(expanded?base:b,'base',expanded)}
        <small class="reason">${reason}</small>
        <span class="score accent">${expanded&&!match?'—':(expanded?match[3]:score)+'%'}</span>
        ${current?'<span class="pick accent row" aria-label="Par escolhido">'+icon('done')+'</span>':button('pick',large?'up':'open',`Escolher ${v.name} sobre ${b.name}`,'icon pick',`data-pair="${i}"`)}
        ${expanded?listen(false):''}</div>`
    }).join('')}</div>
  </section>`
}
function notice() {
  const message = {
    download:'Baixando o modelo · 84 MB', working:'Separando as músicas', ready:forTransition?'Partes prontas':'Prévia pronta',
    cancelled:'Separação cancelada', error:'Não foi possível separar as músicas.',
    declined:'Nada foi baixado.', accepted:'Mashup adicionado ao fim da fila.', undone:'Edição desfeita.',
    fallback:'As partes não ficaram prontas a tempo. A Sala usou a troca de graves sem parar o som.'
  }[job]
  if (!message) return ''
  const failed = job==='error', done = ['accepted','ready'].includes(job)
  return `<div class="job row panel"><span class="row ${failed?'error':done?'success':job==='fallback'?'warning':'soft'}">
    ${icon(failed||job==='fallback'?'warn':done?'done':job==='undone'?'undo':'mix')}</span>
    <div class="grow"><strong>${message}</strong>
    ${['error','working','ready','cancelled'].includes(job)?`<small class="below">${jobName()}${job==='working'?' · Cerca de 2 min por música.':''}</small>`:''}</div>
    ${busy()?`<progress aria-label="${message}" value="${progress}" max="100"></progress><span class="number">${progress}%</span><button data-action="cancel">Cancelar</button>`:''}
    ${failed||job==='cancelled'?'<button data-action="retry">Tentar de novo</button>':''}
    ${job==='ready'?`<button data-action="hear">${forTransition?'Voltar à transição':'Ouvir prévia · 24 s'}</button>`:''}
    ${job==='accepted'?'<button data-action="undo">Desfazer</button>':''}
    ${!busy()?button('dismiss','close','Dispensar'):''}</div>`
}
function ask() {
  dialog.showModal()
}
function runJob() {
  clearInterval(timer)
  timer = setInterval(()=>{
    progress = Math.min(100,progress+2)
    if (progress===100) {
      if (job==='download') {
        consent = true
        job = 'working'
        progress = 0
      } else {
        if (forTransition) prepared.add(forTransition.to.id)
        else {
          prepared.add(voice.id)
          prepared.add(base.id)
        }
        job = 'ready'
        clearInterval(timer)
      }
      render(document.activeElement.dataset.action==='cancel' && job==='ready'?'hear':'',job==='ready'?'Separação pronta':'Separando as músicas')
    } else {
      $('progress').value = progress
      $('progress').nextElementSibling.textContent = progress+'%'
    }
  }, 360)
}
function start() {
  if (!consent && !dialog.open) return ask()
  job = consent?'working':'download'
  dialog.close()
  open = false
  edit = null
  progress = 0
  render('cancel',consent?'Separando as músicas':'Baixando o modelo')
  runJob()
}
const types = {smooth:'Troca suave', bass:'Troca de graves', rise:'Subida', cut:'Corte seco', stems:'Troca por stems'}
function editor() {
  const out = songs[songs.indexOf(edit)-1]?.name ?? 'Chuva de Cobre'
  const labels = kind==='stems' ? ['Voz → Bateria','Baixo → Baixo','Bateria → Voz'] : [types[kind]]
  return `<section class="editor panel" aria-label="Transição de ${out} para ${edit.name}">
    ${button('wait','wait',waiting?'A fila espera você terminar':'A fila continua se arrumando','icon waits',`aria-pressed="${waiting}"`)}
    <div class="kind"><div class="types" role="radiogroup" aria-label="Tipo de transição">
      ${Object.entries(types).map(([id,name])=>button('type',id,name,'',`role="radio" aria-checked="${id===kind}" tabindex="${id===kind?0:-1}" data-kind="${id}"`)).join('')}
    </div><strong>${types[kind]}</strong></div>
    <div class="stack"><div class="row"><strong>${out}</strong><small>→</small><strong class="accent push">${edit.name}</strong></div>
      <div class="map" aria-hidden="true">${labels.map((label,i)=>`<strong>${label}</strong><div class="rail" style="--split:${(labels.length===1?50:18+i*32)*duration/16}%"><b></b></div>`).join('')}</div>
      ${kind==='cut'?'':`<div role="radiogroup" aria-label="Duração" class="row durations">${[8,16].map(s=>`<button data-action="duration" role="radio" aria-checked="${s===duration}" tabindex="${s===duration?0:-1}" class="${s===duration?'primary':''}" data-seconds="${s}">${s} s</button>`).join('')}</div>`}
    </div>
    <div class="finish">${button('apply','done','Aplicar transição','icon primary')}${button('exit','close','Cancelar edição','icon framed')}</div>
    ${kind==='stems'?`<p class="offer">${icon(late?'warn':'stems')}${late?
      '<span class="warning">As partes não ficaram prontas. A Sala vai usar a troca de graves sem parar o som.</span>':
      'Entra a bateria, depois o baixo e por último a voz. A outra música sai na ordem inversa. Se faltar tempo, a Sala usa a troca de graves.'}</p>`:''}
  </section>`
}
const partName = role => role==='voice'?'Voz':'Base'
function dock() {
  return `<footer><div>
    <button class="terminal" data-action="chat" aria-expanded="${chat}">${icon('cli')}Assistente IA${icon(chat?'open':'up')}</button>
    ${chat?`<div class="chat"><div class="choices" role="listbox" aria-label="Citações"></div>
      <div class="row prompt"><b>&gt;</b>${references.map(({song,part},i)=>
        `<button class="tag" data-action="remove" data-ref="${i}" aria-label="Remover ${partName(part)} de ${song.name}">${icon(part)}${partName(part)} de ${song.name}${icon('close')}</button>`).join('')}
        <input id="prompt" role="combobox" aria-label="Pedido" aria-controls="matches" autocomplete="off" placeholder="Escreva seu pedido…">
        ${tool('send','Enviar pedido')}</div>
      <small>@voz · @instrumental &nbsp; ↑ ↓ escolher · Enter citar · Esc fechar</small></div>`:''}
    </div></footer>`
}
let matches, cursor
function search(index=0) {
  const input = $('#prompt'), list = $('.choices')
  list.id = 'matches'
  text = input.value
  const query = text.match(/@([^@]*)$/)?.[1]
  const fold = s => s.toLowerCase().normalize('NFD').replace(/\p{M}/gu,'')
  matches = query===undefined?[]:songs.flatMap(song=>['voice','base'].map(part=>({song,part}))).filter(({song,part})=>{
    const label = (part==='voice'?'voz':'instrumental base')+' '+song.name
    return fold(query).split(' ').every(word=>fold(label).includes(word)) && !references.some(r=>r.song===song&&r.part===part)
  })
  cursor = (index+matches.length)%matches.length || 0
  list.innerHTML = matches.length ? matches.map(({song,part},i)=>`<button tabindex="-1" id="ref${i}" role="option" aria-selected="${i===cursor}" data-action="cite" data-ref="${i}">
    ${icon(part)}${partName(part)} de ${song.name}</button>`).join('') : query===undefined?'':'Nenhum resultado. Tente outro nome.'
  input.setAttribute('aria-expanded',query!==undefined)
  if (matches.length) {
    input.setAttribute('aria-activedescendant','ref'+cursor)
    list.scrollTop=Math.max(0,$('#ref'+cursor).offsetTop-list.offsetTop-68)
  } else input.removeAttribute('aria-activedescendant')
}
function render(target='',message='') {
  hideTip()
  const previous = document.activeElement
  const focus = target || previous.id || previous.dataset.action
  const large = open && layout==='B'
  for (const id of ['A','B']) $('#'+id).setAttribute('aria-pressed',id===layout)
  app.innerHTML = `<header class="room-header"><div class="brand">${icon('base')}<span>deej<b>Ai</b></span></div>
    <h1 class="title">Sala</h1><div class="icons">${tool('file','Projeto')}${tool('folder','Abrir projeto')}${tool('save','Salvar')}</div>
    <span class="name soft">Projeto novo</span><div class="icons push">
      ${button('undo','undo','Desfazer','icon',history.length?'':'aria-disabled="true"')}
      ${button('redo','redo','Refazer','icon',future.length?'':'aria-disabled="true"')}</div></header>
    ${player()}<main class="queue">
    ${large?'':`<div class="row"><h2 class="title">Fila · ${songs.length+Number(!!applied.mix)}</h2><small>Ordem automática</small>
      <div class="icons push"><button data-action="mix" ${busy()?'data-tip="Espere a separação terminar ou cancele para escolher outro par."':''} class="${open?'active':''}" aria-expanded="${open}">${icon('mix')}Mashup</button>
      ${tool('music','Adicionar músicas')}${tool('add','Adicionar pasta')}</div></div>`}
    ${notice()}${open?mashup():''}${edit?editor():''}${large?'':queue()}</main>${dock()}`
  if (chat) {
    $('#prompt').value = text
    search()
  }
  if (focus && (target || previous!==document.body)) {
    const node = document.getElementById(focus) || $(`[data-action="${focus}"][aria-checked=true]`) ||
      $(`[data-action="${focus}"][data-pair="${selected}"]`) || $(`[data-action="${focus}"]`) || $('[data-action=mix]')
    node.focus({preventScroll:!target})
    if (target==='voice' && innerWidth<651) $('.mix').scrollIntoView({block:'start'})
  }
  if (message) $('#live').textContent = message
}
function save(change) {
  history.push(applied)
  future = []
  applied = {...applied,...change}
}
function changeHistory(undo) {
  const source = undo?history:future
  if (!source.length) return
  ;(undo?future:history).push(applied)
  applied = source.pop()
  if (!busy()) job = undo?'undone':''
  render(undo?'redo':'undo',undo?'Edição desfeita':'Edição refeita')
}
function preview() {
  if (!ready()) {playing=false;return start()}
  if (elapsed>=24) elapsed = 0
  playing = !playing
  job = ''
  open = true
  edit = null
  render('preview',playing?'Tocando a prévia':'Prévia em pausa')
}
function tick() {
  if (!playing) return
  elapsed = Math.min(24,elapsed+.25)
  $('.waves').style.setProperty('--point',elapsed/24*100+'%')
  $('#clock').textContent = clock(elapsed)+' / 00:24'
  $('#seek').value = elapsed
  if (elapsed===24) {
    playing = false
    render('','Fim da prévia')
  }
}
setInterval(tick,250)
scene.onchange = reset
document.addEventListener('change',({target})=>{
  if (!['voice','base'].includes(target.id)) return
  const song = songs.find(s=>s.id===target.value)
  drafts.push([voice,base])
  if (target.id==='voice') voice = song
  else base = song
  playing = false
  elapsed = 0
  job = ''
  render(target.id,pairName())
})
document.addEventListener('input',({target})=>{
  if (target.id==='prompt') search()
  if (target.id==='seek') {
    elapsed = Number(target.value)
    $('.waves').style.setProperty('--point',elapsed/24*100+'%')
    $('#clock').textContent = clock(elapsed)+' / 00:24'
  }
})
document.addEventListener('click',event=>{
  const node = event.target.closest('[data-action]')
  if (!node || node.hasAttribute('aria-disabled')) return
  const {action,pair,id,ref} = node.dataset
  switch (action) {
    case 'layout': layout=node.id; if (!busy()) {open=true;edit=null;job='';forTransition=false} break
    case 'room': paused=!paused; break
    case 'mix':
      if (busy()) return render('cancel','Espere a separação terminar ou cancele para escolher outro par.')
      open=!open; playing=false; edit=null
      if (open) {job='';forTransition=false}
      return render(open?'voice':'mix')
    case 'sample':
      if (Number(pair)!==selected || layout==='B' && (voice!==pairs[pair][0] || base!==pairs[pair][1])) choose(Number(pair))
      forTransition=false
      return preview()
    case 'pick': choose(Number(pair)); job=''; return render('voice',pairName())
    case 'restore':
      [voice,base]=drafts.pop()
      elapsed=0; playing=false
      return render('swap',pairName())
    case 'swap': drafts.push([voice,base]); [voice,base]=[base,voice]; elapsed=0; playing=false; job=''; return render('swap',pairName())
    case 'hear':
      if (forTransition) {
        edit=forTransition.to; kind='stems'; job=''
        return render('type')
      }
    case 'preview': forTransition=false; return preview()
    case 'download': case 'retry': return start()
    case 'decline': dialog.close(); job='declined'; return render(edit?'type':'preview','Nada foi baixado')
    case 'cancel': clearInterval(timer); job=consent?'cancelled':'declined'; return render(consent?'retry':'mix','Operação cancelada')
    case 'dismiss': job=''; return render('mix')
    case 'accept':
      save({mix:{name:pairName(),time:'00:24'}})
      job='accepted'; open=false; playing=false
      return render('undo','Mashup adicionado ao fim da fila')
    case 'undo': case 'redo': return changeHistory(action==='undo')
    case 'transition':
      open=false; playing=false; late=false
      edit = songs.find(s=>s.id===id)
      kind = 'stems'
      return render('type')
    case 'type': kind=node.dataset.kind; break
    case 'duration': duration=Number(node.dataset.seconds); break
    case 'wait': waiting=!waiting; break
    case 'apply':
      if (kind==='stems' && !late && !prepared.has(edit.id) && !busy()) {
        forTransition={from:songs[songs.indexOf(edit)-1]?.name ?? 'Chuva de Cobre',to:edit}
        return start()
      }
      if (kind==='stems' && (late || busy())) {
        if (busy()) $('#live').textContent='A Sala vai usar a troca de graves.'
        else job='fallback'
      }
      save({transition:{song:edit,label:types[(late||busy())&&kind==='stems'?'bass':kind]+(kind==='cut'?'':' · '+duration+' s')}})
      // After either action, focus returns to the song that opened the editor.
    case 'exit': {
      const source = edit.id
      edit=null
      render()
      $(`[data-id="${source}"]`).focus()
      return
    }
    case 'chat': chat=!chat; return render(chat?'prompt':'chat')
    case 'cite':
      references.push(matches[ref])
      text=text.replace(/@[^@]*$/,'')
      return render('prompt','Citação adicionada')
    case 'remove': references.splice(Number(ref),1); return render('prompt','Citação removida')
  }
  render()
})
document.addEventListener('keydown',event=>{
  const {target,key,ctrlKey} = event
  if (dialog.open) return
  if (target.id==='prompt') {
    if (matches.length && ['ArrowUp','ArrowDown','Enter'].includes(key)) {
      event.preventDefault()
      return key==='Enter'?$('#ref'+cursor).click():search(cursor+(key==='ArrowUp'?-1:1))
    }
    if (key==='Escape' && text.includes('@')) {
      target.value=text.replace(/@[^@]*$/,'')
      return search()
    }
    if (key!=='Escape') return
  }
  if (target.role==='radio' && key.startsWith('Arrow')) {
    event.preventDefault()
    const items = [...target.parentNode.children]
    const step = ['ArrowUp','ArrowLeft'].includes(key)?-1:1
    return items[(items.indexOf(target)+step+items.length)%items.length].click()
  }
  if (target.tagName==='SELECT' && key!=='Escape' && !ctrlKey) return
  if (ctrlKey && key==='z' && open && drafts.length) {event.preventDefault();return $('[data-action=restore]').click()}
  if (ctrlKey && ['z','y'].includes(key)) {event.preventDefault();changeHistory(key==='z')}
  if (key==='Escape') {
    if (!tip.hidden) return hideTip()
    if (chat) $('[data-action=chat]').click()
    else if (edit) $('[data-action=exit]').click()
    else if (open) $('[data-action=mix]').click()
  }
})
let delay
function hideTip() { clearTimeout(delay); tip.hidden=true }
function showTip(event) {
  hideTip()
  const item = event.target.closest('[data-tip]')
  if (!item || dialog.open || (event.type==='focusin' && !item.matches(':focus-visible'))) return
  delay=setTimeout(()=>{
    if (!item.isConnected) return
    const bounds=item.getBoundingClientRect()
    tip.textContent=item.dataset.tip
    tip.hidden=false
    tip.style.left=Math.max(8,Math.min(innerWidth-tip.offsetWidth-8,bounds.left+(bounds.width-tip.offsetWidth)/2))+'px'
    tip.style.top=(bounds.bottom+tip.offsetHeight+8<innerHeight?bounds.bottom+6:bounds.top-tip.offsetHeight-6)+'px'
  },event.type==='focusin'?0:250)
}
for (const name of ['pointerover','focusin']) document.addEventListener(name,showTip)
for (const name of ['pointerout','focusout','pointerdown','scroll']) document.addEventListener(name,hideTip,true)
reset()
