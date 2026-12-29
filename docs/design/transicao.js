const get = id => document.getElementById(id)
const fields = {
  preset: ['Predefinição', 'Ajusta tudo', ['Automática', 'Troca suave', 'Entrada direta', 'Personalizada']],
  bars: ['Duração', '4 batidas por compasso', ['2 compassos · 4 s', '4 compassos · 8 s', '8 compassos · 16 s']],
  volume: ['Volume', 'Como B entra', ['Aos poucos', 'De uma vez'], 'mint'],
  bass: ['EQ · graves', 'Quando o baixo muda', ['Sem troca', 'No meio', 'Perto do fim'], 'peach'],
  filter: ['Filtro', 'Sons graves de B', ['Sem filtro', 'Libera até o meio', 'Libera até o fim'], 'lilac'],
  echo: ['Efeitos', 'Na saída de A', ['Nenhum', 'Eco curto']],
  loop: ['Loop', 'Repetir trecho de A', ['Sem repetição', 'Repetir 4 compassos']],
  align: ['Alinhar batidas', 'Tocar no mesmo ritmo', ['Desligado', 'Ligado']]
}
const presets = [
  { bars: 2, volume: 1, bass: 1, filter: 1, echo: 0, loop: 0, align: 1 },
  { bars: 1, volume: 0, bass: 0, filter: 0, echo: 0, loop: 0, align: 1 },
  { bars: 0, volume: 1, bass: 0, filter: 0, echo: 1, loop: 0, align: 1 }
]
const same = (a, b) => Object.keys(a).every(key => a[key] === b[key])
let saved = presets[0], draft = saved
const bars = () => 2 ** (draft.bars + 1)
const duration = () => bars() * 2
const color = key => 'var(--track-' + fields[key][3] + ')'

for (const [key, [name, hint, options, hue]] of Object.entries(fields)) {
  const row = document.createElement('div')
  row.className = 'setting'
  if (hue) row.style.setProperty('--line', color(key))
  row.innerHTML = `<label for="${key}">${name}<small id="${key}Hint">${hint}</small></label>
    <select id="${key}">${options.map(option => `<option>${option}</option>`).join('')}</select>`
  get('settings').append(row)
  get(key).onchange = event => {
    stop()
    const choice = event.target.selectedIndex
    draft = key === 'preset' ? presets[choice] : { ...draft, [key]: choice }
    if (bars() < 8 && draft.loop) draft = { ...draft, loop: 0 }
    update()
  }
}
get('preset').options[3].disabled = true

function update() {
  for (const key in draft) get(key).selectedIndex = draft[key]
  const preset = presets.findIndex(p => same(p, draft))
  get('preset').selectedIndex = preset < 0 ? 3 : preset
  const blocked = bars() < 8
  get('loop').setAttribute('aria-disabled', blocked)
  get('loop').options[1].disabled = blocked
  get('loopHint').textContent = blocked ? 'Precisa de 8 compassos' : fields.loop[1]
  get('save').disabled = same(saved, draft)
  get('status').textContent = blocked ? 'Loop indisponível · aumente a duração.' :
    get('save').disabled ? '' : 'Alterações sem salvar'
  draw()
  position(0)
}

// Each curve is normalized to its own scale. A and B share the same time axis.
function level(key, incoming, t) {
  if (key === 'volume') return incoming ? (draft.volume ? 1 : t) : 1 - t
  if (key === 'filter') return Math.min(1, t * (draft.filter === 1 ? 2 : 1))
  const swap = draft.bass === 1 ? 0.5 : 0.75
  const rise = Math.max(0, Math.min(1, (t - swap) * bars() * 4 + 0.5))
  return incoming ? rise : 1 - rise
}

function draw() {
  const count = bars(), total = count + 2
  const width = 100 / total
  const x = t => (1 + count * t) * 1000 / total
  let html = `<div class="window" style="left:${width}%;right:${width}%"></div><div class="ruler">`
  for (let i = 1; i <= count; i++) html += `<span style="left:${(i + 0.5) * width}%">${i}</span>`
  html += '</div>'
  for (const incoming of [false, true]) {
    const title = incoming ? 'B · Lume' : 'A · Maré'
    let wave = '', grid = ''
    for (let i = 0; i < 1000; i += 3) {
      if (incoming ? i < x(0) : i > x(1)) continue
      const beat = (i * total / 1000 - 1) * 4
      const phase = incoming && !draft.align ? beat * 0.97 : beat
      const pulse = Math.exp(-4 * (phase - Math.floor(phase)))
      const noise = Math.abs(Math.sin(i * 321.7 + Number(incoming)))
      const h = (10 + pulse * 24 + 7 * Math.sin(phase * 2.7)) * (0.4 + noise * 0.6)
      wave += `M${i} ${60 - h}v${2 * h}`
    }
    for (let i = 1; i < count; i++) grid += `M${x(i / count)} 0v100`
    const curves = ['volume', ...draft.bass ? ['bass'] : [], ...incoming && draft.filter ? ['filter'] : []]
    html += `<div class="lane"><svg viewBox="0 0 1000 100" preserveAspectRatio="none">
      <path d="${wave}" stroke="var(--track-sky)" stroke-opacity=".32" stroke-width="2"/>
      <path d="${grid}" stroke="var(--border-control)" stroke-opacity=".55" vector-effect="non-scaling-stroke"/>
      <path d="${grid}" stroke="var(--border-control)" stroke-dasharray="7 1000" vector-effect="non-scaling-stroke"/>`
    for (const key of curves) {
      const top = { volume: 27, bass: 36, filter: 45 }[key]
      let path = incoming && key === 'volume' && draft.volume ? `M${x(0)} 93L` : 'M'
      for (let i = 0; i <= 128; i++) {
        path += `${x(i / 128)} ${top + 46 * (1 - level(key, incoming, i / 128))} `
      }
      const dash = { volume: 'none', bass: '8 4', filter: '2 5' }[key]
      html += `<path d="${path}" stroke="${color(key)}" stroke-dasharray="${dash}" stroke-linecap="round"
        vector-effect="non-scaling-stroke" stroke-width="3" fill="none"/>`
    }
    html += `</svg><strong>${title}</strong></div>`
  }
  get('chart').innerHTML = html + '<div id="cursor"></div>'
  get('chart').setAttribute('aria-label', `Maré sai aos poucos. Lume entra ${get('volume').value}.
    ${get('bars').value}. Graves: ${get('bass').value}. Filtro: ${get('filter').value}.`)
}

let audio, frame
function position(seconds) {
  get('cursor').style.left = (1 + seconds / 2) * 100 / (bars() + 2) + '%'
  get('clock').textContent = Math.floor(seconds) + ' s / ' + duration() + ' s'
}
function stop() {
  cancelAnimationFrame(frame)
  audio?.close()
  audio = null
  get('play').textContent = '▶ Ouvir'
  position(0)
}

// Two sets of synthetic test pulses, with independent low and high components.
function pulse(time, frequency, gain) {
  const tone = audio.createOscillator(), envelope = audio.createGain()
  tone.frequency.value = frequency
  envelope.gain.setValueAtTime(0, time)
  envelope.gain.linearRampToValueAtTime(gain, time + 0.006)
  envelope.gain.exponentialRampToValueAtTime(0.00001, time + 0.19)
  tone.connect(envelope).connect(audio.destination)
  tone.start(time)
  tone.stop(time + 0.2)
}
get('play').onclick = () => {
  if (audio) return stop()
  audio = new AudioContext()
  get('play').textContent = '■ Parar'
  for (const incoming of [false, true]) {
    const step = incoming && !draft.align ? 0.515 : 0.5
    for (let i = 0; i * step < duration(); i++) {
      const time = i * step, t = time / duration()
      const beat = !incoming && draft.loop ? i % 16 : i
      const gain = level('volume', incoming, t) * (beat % 4 ? 0.07 : 0.13)
      const bass = draft.bass ? level('bass', incoming, t) : 1
      const filter = incoming && draft.filter ? level('filter', true, t) : 1
      pulse(time, incoming ? 105 : 75, gain * bass * filter)
      if (incoming) pulse(time, 260, gain * filter * 0.6)
      const tick = incoming ? 880 : beat < 16 ? 440 : 330
      pulse(time, tick, gain * 0.45)
      if (!incoming && draft.echo) pulse(time + 0.25, tick, gain * 0.22)
    }
  }
  function advance() {
    if (audio.currentTime >= duration()) return stop()
    position(audio.currentTime)
    frame = requestAnimationFrame(advance)
  }
  advance()
}

function finish(save) {
  stop()
  if (save) saved = draft
  get('result').textContent = save ? 'Transição salva nesta demonstração.' : 'Transição mantida.'
  get('editor').hidden = true
  get('queue').hidden = false
  get('open').focus()
}
get('save').onclick = () => finish(true)
get('discard').onclick = () => finish(false)
get('open').onclick = () => {
  draft = saved
  get('queue').hidden = true
  get('editor').hidden = false
  update()
  get('preset').focus()
}
document.addEventListener('keydown', event => {
  if (event.key === 'Escape' && !get('editor').hidden) finish(false)
})
update()
