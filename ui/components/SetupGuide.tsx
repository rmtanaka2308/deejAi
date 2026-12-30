import { Check, Clock, CodeXml, Copy, Download, ExternalLink, Globe, Grid2x2, Info, KeyRound, LoaderCircle, LockKeyhole, RotateCw, Route, Sparkle, Terminal, TriangleAlert, type LucideIcon } from 'lucide-react'
import { useEffect, useRef, useState, type ReactNode } from 'react'
import { copyText, guides, isEnvGuide, missedText, type SetupStep } from '../chat/setup'
import { agentNames } from '../chat/texts'
import type { ChatAgent, ChatAgentKind, ChatSystem } from '../contract.generated'
import { Button } from './Button'
import './theme.css'

const spin = '[animation:turn_var(--motion-turn)]'
export const body = 'flex min-h-0 flex-col gap-6 overflow-y-auto px-6 py-6 narrow:gap-4 narrow:px-4 narrow:py-4'
const foot = 'flex flex-wrap items-center gap-3 border-t border-border px-6 py-3 narrow:px-4 [&_button]:ml-auto narrow:[&_button]:w-full'
const small = 'text-sm text-muted-foreground'
/** All are drawings of ours, and not the marks of the companies. */
const marks: Record<ChatAgentKind, readonly [LucideIcon, string]> = {
  claude: [Sparkle, 'var(--track-peach)'],
  codex: [CodeXml, 'var(--track-mint)'],
  openrouter: [Route, 'var(--track-lilac)'],
}

export function Mark({ agent, big }: { agent: ChatAgentKind, big?: boolean }) {
  const [Icon, color] = marks[agent]
  return <span style={{ color }} className={'inline-grid shrink-0 place-items-center rounded-lg bg-secondary '
    + (big ? 'size-[calc(1.5*var(--height-control))] [&_svg]:size-6' : 'size-control [&_svg]:size-[calc(var(--space-lg)+var(--space-xs))]')}><Icon /></span>
}
function Note({ icon: Icon, children }: { icon: LucideIcon, children: ReactNode }) {
  return <p className={'flex items-start gap-2 [&_svg]:size-4 [&_svg]:shrink-0 ' + small}><Icon /><span>{children}</span></p>
}
function Notice({ children }: { children: ReactNode }) {
  return <p className="flex items-start gap-3 rounded-sm border border-warning px-3 py-2 [&_svg]:size-[calc(var(--space-lg)+var(--space-xs))] [&_svg]:shrink-0 [&_svg]:text-warning">
    <TriangleAlert /><span>{children}</span></p>
}
const Key = ({ children, typed }: { children: ReactNode, typed?: boolean }) => <kbd className={'inline-flex items-center gap-1 rounded-sm border border-input '
  + 'bg-background px-2 py-1 font-semibold text-foreground [&_svg]:size-3 ' + (typed ? 'border-dashed font-mono' : 'border-b-2')}>{children}</kbd>
const Keys = ({ children }: { children: ReactNode }) => <span className={'flex flex-wrap items-center gap-2 ' + small}>{children}</span>

/** One thing to do. What comes after its title stays under it. */
function Do({ icon: Icon, title, children }: { icon: LucideIcon, title: string, children?: ReactNode }) {
  return <li className="grid grid-cols-[var(--height-control)_minmax(0,1fr)] items-center gap-x-3 gap-y-2 *:col-start-2">
    <span className="col-start-1! grid size-control place-items-center rounded-lg bg-secondary text-muted-foreground [&_svg]:size-[calc(var(--space-lg)+var(--space-xs))]"><Icon /></span>
    <span className="row-start-1 font-semibold">{title}</span>
    {children}
  </li>
}

function Command({ text, first, say }: { text: string, first?: boolean, say: (words: string) => void }) {
  const [copied, setCopied] = useState<boolean>()
  const code = useRef<HTMLElement>(null)
  useEffect(() => {
    if (!copied) return
    const timer = setTimeout(() => setCopied(undefined), 2000)
    return () => clearTimeout(timer)
  }, [copied])
  async function copy() {
    const done = await copyText(text, code.current!)
    setCopied(done)
    say(done ? 'Comando copiado.' : failed)
  }
  const failed = 'Não deu para copiar. Selecione o comando e aperte Ctrl+C.', long = text.length > 48
  return <div className="flex min-w-0 flex-col gap-1 self-stretch narrow:col-start-1! narrow:col-end-3">
    <div className={'flex min-w-0 items-center gap-2 rounded-sm border border-input bg-background py-1 pr-1 pl-3 '
      + (long ? 'narrow:flex-col narrow:items-stretch narrow:p-2' : '')}>
      <code ref={code} className="min-w-0 flex-1 font-mono text-sm wrap-anywhere select-all">{text}</code>
      <Button variant="outline" data-first={first || undefined} onClick={copy}>
        {copied ? <><Check className="text-success" />Copiado</> : <><Copy />Copiar</>}</Button>
    </div>
    {copied === false && <p className="text-sm text-warning">{failed}</p>}
  </div>
}

function OpenTerminal({ system, fresh }: { system: ChatSystem, fresh?: boolean }) {
  return <Do icon={Terminal} title={fresh ? 'Abra um Terminal novo' : 'Abra o Terminal'}>
    {system === 'windows' ? <Keys><Key><Grid2x2 />Windows</Key> digite <Key typed>powershell</Key> <Key>Enter</Key></Keys>
      : <Keys><Key>Ctrl</Key><Key>Alt</Key><Key>T</Key> ou procure “Terminal”</Keys>}
  </Do>
}
function Paste({ text, system, say }: { text: string, system: ChatSystem, say: (words: string) => void }) {
  return <Do icon={Copy} title="Copie, cole lá e aperte Enter">
    <Command key={text} text={text} first say={say} />
    <Keys>Colar: <Key>Ctrl</Key>{system === 'linux' && <Key>Shift</Key>}<Key>V</Key></Keys>
  </Do>
}

const stages: [LucideIcon, string][] = [[Download, 'Instalar'], [KeyRound, 'Entrar'], [Check, 'Pronto']]
function Stages({ at }: { at: number }) {
  return <ol className="flex list-none items-center gap-2 text-sm font-semibold text-muted-foreground">{stages.map(([Icon, name], i) => {
    const done = i < at || at === 2, now = i === at && !done
    return <li key={name} aria-current={i === at ? 'step' : undefined} className={'flex items-center gap-2 ' + (i ? 'flex-1' : '')}>
      {i > 0 && <span className={'h-[2px] min-w-3 flex-1 [transition:background-color_var(--motion-settle)] ' + (i <= at ? 'bg-success' : 'bg-border')} />}
      <span className={'grid size-control place-items-center rounded-[50%] border-2 [&_svg]:size-4 '
        + (done ? 'border-success text-success' : now ? 'border-primary text-primary' : 'border-border')}>
        {i < at ? <Check /> : <Icon />}</span>
      <b className={'font-semibold ' + (now ? 'text-foreground' : i === at ? '' : 'narrow:sr-only')}>{name}</b>
    </li>
  })}</ol>
}

/** The end of a step, or something that is not a list of things to do. */
function Big({ icon: Icon, look, title, children }: { icon: LucideIcon, look: string, title: string, children?: ReactNode }) {
  return <div className="flex flex-col items-center gap-3 py-4 text-center">
    <span className={'grid size-[calc(2*var(--height-control))] place-items-center rounded-[50%] border-2 border-current [&_svg]:size-[calc(var(--space-xl)+var(--space-xs))] ' + look}><Icon /></span>
    <h3 className="text-lg font-semibold">{title}</h3>
    {children && <p className="max-w-[42ch] text-balance text-muted-foreground">{children}</p>}
  </div>
}

export function Choice({ agents, onPick }: { agents: ChatAgentKind[], onPick: (agent: ChatAgentKind) => void }) {
  const hasOpenRouter = agents.includes('openrouter')
  return <div className={body}>
    <div className={'grid gap-3 ' + (agents.length >= 3 ? 'grid-cols-3 narrow:grid-cols-1' : 'grid-cols-2')}>{agents.map((agent, i) => <button type="button" key={agent} data-first={!i || undefined} onClick={() => onPick(agent)}
      className="flex cursor-pointer flex-col items-center gap-2 rounded-sm border border-input bg-background px-3 py-4 font-semibold hover:border-primary">
      <Mark agent={agent} big />{agentNames[agent]}<span className={'font-[400] ' + small}>{guides[agent].short}</span></button>)}</div>
    <Note icon={LockKeyhole}>{hasOpenRouter
      ? 'Claude Code e Codex rodam no seu computador com a sua conta. No OpenRouter, a conversa e os resultados de ferramentas são enviados ao serviço e aos provedores (só modelos gratuitos). O deejAi nunca pede senhas ou chaves na tela.'
      : 'A IA roda no seu computador, com a sua conta. O deejAi nunca vê a sua senha.'}</Note>
  </div>
}

/** `step` and `status` are the last ones known, so nothing jumps while the app checks. */
export function Guide({ agent, step, status, system, checking, missed, onCheck, onTalk, say }: {
  agent: ChatAgentKind, step: SetupStep, status?: ChatAgent, system: ChatSystem, checking: boolean, missed: boolean
  onCheck: () => void, onTalk: () => void, say: (words: string) => void
}) {
  const name = agentNames[agent], guide = guides[agent]
  const alert = missed && <Notice>{missedText(agent, step)}</Notice>
  const check = (first?: boolean) => <Button data-retry data-first={first || undefined} aria-busy={checking} onClick={onCheck}>
    <RotateCw className={checking ? spin : undefined} />{checking ? 'Verificando…' : 'Verificar de novo'}</Button>

  if (step === 'checking') return <div className={body}><Big icon={LoaderCircle} look={'border-popover! text-muted-foreground [&_svg]:' + spin}
    title={`Procurando o ${name}…`}>Leva alguns segundos.</Big></div>
  if (isEnvGuide(guide)) {
    const privacy = 'Ao enviar, a conversa e os resultados de ferramentas serão enviados ao OpenRouter e aos provedores do modelo escolhido. O áudio fica no computador.'
    const freeOnly = 'Só modelos gratuitos com ferramentas (padrão openrouter/free e modelos :free), sem esforço.'
    if (step === 'ready') return <>
      <div className={body}>
        <Big icon={Check} look="text-success" title="Tudo pronto">{freeOnly}</Big>
        <Note icon={Info}>{privacy}</Note>
      </div>
      <div className={foot}><Button data-first onClick={onTalk}><Terminal />Conversar com o {name}</Button></div>
    </>
    if (step === 'login' || step === 'missing' || step === 'outdated') return <>
      <div className={body}>
        {alert}
        <Note icon={Info}>{`O ${name} usa uma conta padrão única, sem pasta de conta e sem login por CLI.`}</Note>
        <ol className="flex list-none flex-col gap-4">
          <Do icon={KeyRound} title={`Defina ${guide.envVar} no ambiente antes de iniciar o deejAi`}>
            <Command text={guide.example[system]} say={say} />
            <span className={small}>Crie uma chave em openrouter.ai/settings/keys. Execute o comando no {system === 'windows' ? 'PowerShell' : 'Bash'}, cole a chave quando o terminal pedir e pressione Enter. Feche o deejAi e abra o executável pelo mesmo terminal.</span>
          </Do>
          <Do icon={Info} title="Só modelos gratuitos e envio de dados">
            <span className={small}>{`${freeOnly} ${privacy}`}</span>
          </Do>
        </ol>
        <Note icon={LockKeyhole}>O deejAi não pede, não exibe e não salva sua chave no app ou no chat.</Note>
      </div>
      <div className={foot}>{check(true)}</div>
    </>
    return <>
      <div className={body}>{alert}<Big icon={TriangleAlert} look="text-destructive" title={status?.problem?.text ?? ''}>{status?.problem?.hint}</Big></div>
      <div className={foot}>{check(true)}</div>
    </>
  }

  const { account, program, help, success, login, update, [system]: own } = guide
  const more = (children?: ReactNode) => <details className={small}>
    <summary className="w-fit cursor-pointer rounded-sm hover:text-foreground">Deu algum problema?</summary>
    <div className="flex flex-col items-start gap-2 pt-2">{children}
      <a href={help} target="_blank" rel="noreferrer" className="inline-flex items-center gap-2 rounded-sm text-primary hover:underline [&_svg]:size-4">
        <ExternalLink />Ajuda oficial (em inglês)</a></div>
  </details>

  if (step === 'ready') return <>
    <div className={body}><Stages at={2} /><Big icon={Check} look="text-success" title="Tudo pronto">Peça uma música, uma troca ou uma ordem nova para a fila.</Big></div>
    <div className={foot}><Button data-first onClick={onTalk}><Terminal />Conversar com o {name}</Button></div>
  </>
  if (step === 'missing') return <>
    <div className={body}><Stages at={0} />{alert}
      <ol className="flex list-none flex-col gap-4"><OpenTerminal system={system} /><Paste text={own.install} system={system} say={say} />
        <Do icon={Clock} title={`Espere aparecer “${success}”`}><span className={small}>Pode ficar parado por alguns minutos.
          {agent === 'codex' && ' Se perguntar “Start Codex now?”, responda N.'}</span></Do></ol>
      {more(agent === 'claude' && system === 'windows' && <span>“irm” não foi reconhecido? Essa janela é o Prompt de Comando. Abra o PowerShell.</span>)}</div>
    <div className={foot}><span className={small}>{account}</span>{check()}</div>
  </>
  if (step === 'login') return <>
    <div className={body}><Stages at={1} />{alert}
      <ol className="flex list-none flex-col gap-4"><OpenTerminal system={system} fresh /><Paste text={login} system={system} say={say} />
        <Do icon={Globe} title="Entre na conta no navegador que abrir" /></ol>
      <Note icon={LockKeyhole}>Você entra pelo navegador. O deejAi nunca vê a sua senha.</Note>
      {more(<><span>O Terminal não reconhece “{program}”? Use este comando:</span><Command text={own.path} say={say} /></>)}</div>
    <div className={foot}>{check()}</div>
  </>
  if (step === 'outdated') return <>
    <div className={body}>{alert || <Notice>Este {name} é antigo e ainda não funciona com o deejAi.</Notice>}
      <ol className="flex list-none flex-col gap-4"><OpenTerminal system={system} /><Paste text={update} system={system} say={say} /></ol>{more()}</div>
    <div className={foot}>{check()}</div>
  </>
  return <>
    <div className={body}>{alert}<Big icon={TriangleAlert} look="text-destructive" title={status?.problem?.text ?? ''}>{status?.problem?.hint}</Big>{more()}</div>
    <div className={foot}>{check(true)}</div>
  </>
}
