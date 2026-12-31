# Contrato de comandos v1

O arquivo `v1.schema.json` usa JSON Schema 2020-12. A raiz descreve um pedido. Em `$defs` ficam também `Response`, `ChangeEvent`, `Job`, `RoomStatus`, `RoomReading`, `ChatStatus`, `ChatText` e `ProjectSnapshot`. O CMake embute o esquema no motor.

Na thread de mensagens, `handleRequest` recebe o barramento da sessão e texto JSON em UTF-8. O WebView chama `projectRequest` e escuta `projectChanged`. Cada pedido admite até 1 MiB e profundidade 32, com a raiz no nível zero. Chaves repetidas, caracteres NUL e amostras fora do intervalo inteiro seguro do JavaScript são recusados.

```json
{"op":"execute","command":{"kind":"set_volume","targetId":"master","volumeDb":-3}}
```

O esquema é validado antes das regras de negócio do barramento. Um pedido com dois erros pode, portanto, devolver um código diferente do que o barramento daria sozinho. Por exemplo, um volume fora dos limites é recusado antes de o motor procurar o destino. O caminho aponta para o campo ou, quando o motor não o identifica, para o comando, o grupo ou a operação.

Use `executeGroup` para um grupo atômico. Para reunir os passos de um arraste, use `withTransaction(label, fn)` ou o par `beginTransaction` e `commitTransaction`. Se a função falhar, o cliente tenta fechar a transação e propaga o erro original. Se a página recarregar durante o arraste, o motor confirma as alterações já aplicadas como um único passo de desfazer.

## Desfazer e refazer

O que o app monta sozinho com a música tocando entra no histórico como passo automático, pelo `executeAutomaticGroup` do barramento. Só o código C++ do app usa essa função: tudo o que chega pelo contrato é edição da pessoa.

- Desfazer leva os passos automáticos do topo junto com a última edição da pessoa. Refazer traz a edição e os automáticos que vinham logo depois dela.
- Só com passos automáticos no histórico, `canUndo` é falso.
- Um passo automático depois de um desfazer mantém o refazer. Ele sai no próximo desfazer ou refazer, a menos que a pessoa edite antes.
- Com um arraste aberto, o passo automático é recusado com `GroupAlreadyActive`, e quem o enviou tenta de novo quando o arraste terminar.

Quem instala `BridgeServices::reviewHistory` decide sobre cada `undo` e `redo` antes de ele valer. A função recebe o projeto como está e como ficaria. Ela pode acrescentar comandos automáticos ao mesmo passo ou recusar. Na recusa, nada muda, e a resposta traz `HistoryRefused` com o motivo em `message`.

Ela também pode pular um passo que não mudaria nada para a pessoa, como a entrada de um arquivo que não abriu. O barramento segue então para a edição anterior ou, ao refazer, para a seguinte, e pergunta de novo. O passo pulado continua no histórico, e tudo sai em uma revisão só. Se todos os que restam forem pulados, a resposta é a mesma de quando não há o que desfazer ou refazer, e nada muda. `canUndo` e `canRedo` não consultam essa função, então ainda podem ser verdadeiros nesse caso.

## Efeitos

`EffectTypes`, no esquema, lista os tipos de efeito e, para cada parâmetro, a unidade (`unit`), os limites (`minimum` e `maximum`), o valor inicial (`default`) e se aceita uma curva (`acceptsCurve`). Um parâmetro sem `unit` não tem unidade. A interface recebe tudo isso pronto:

```ts
import { effectTypes } from './contract.generated'
effectTypes.eq3.lowGainDb // { unit: 'dB', minimum: -48, maximum: 24, default: 0, acceptsCurve: true }
```

O motor continua usando `effectTypes()`, em `core/ProjectModel.cpp`, e um teste falha se os dois divergirem. Para mudar um efeito, mude os dois lugares.

`EffectTypes` só informa. O `type` e os `params` dos comandos continuam livres no esquema, e quem recusa um efeito inválido é o barramento. Se o esquema recusasse antes, o código e o caminho do erro mudariam.

## Descrições

Toda definição e todo campo do esquema têm `description`, menos os de valor fixo (`const`), como `kind` e `op`. Ela vira o comentário do tipo em TypeScript e vai servir às ferramentas da IA, que nunca viu o projeto. Um teste falha se faltar alguma, ou se a unidade não aparecer em um campo que a traz no nome, como `startBeat` ou `volumeDb`.

- Escreva em inglês uma frase curta: na definição de um comando, o que ele faz e quando falha, se não for óbvio; no campo, o sentido e a unidade.
- O que o projeto guarda e o motor ainda não toca leva a frase `Stored, but not heard yet.`, sempre igual. Quando passar a tocar, procure por ela e apague.

## Automação

Uma curva muda o volume ou o ganho de uma banda do EQ ao longo da música, na faixa ou no master, ao tocar e ao renderizar.

```json
{"op":"execute","command":{"kind":"add_automation_points","targetId":"master","param":"volumeDb","points":[[64,0],[80,-12]]}}
```

- `targetId` é o id da faixa ou `master`. Barramentos são recusados com `InvalidTarget`.
- `param` é `volumeDb`, de -120 a 12 dB, ou um ganho do EQ: `<id do efeito>.lowGainDb`, de -48 a 24 dB, e `<id do efeito>.midGainDb` ou `<id do efeito>.highGainDb`, de -24 a 24 dB. O efeito precisa ser um `eq3` do mesmo canal. Qualquer outro parâmetro, inclusive as frequências do EQ, é recusado com `InvalidValue`, e um valor fora da faixa, com `OutOfRange`.
- Para criar o EQ já com a curva, envie `add_effect` e `add_automation_points` no mesmo grupo, nesta ordem. `remove_effect` remove as curvas do efeito no mesmo passo, e desfazer traz tudo de volta.
- `add_automation_points` mescla os pontos `[batida, valor]` com os que já existem. Em uma batida que já tem ponto, troca o valor. Para mover um ponto de batida, use `clear_automation` e envie a curva de novo, no mesmo grupo.
- Os pontos podem vir em qualquer ordem. Uma batida repetida no mesmo comando é recusada com `InvalidValue`, porque não dá para saber qual valor vale. Batidas que ficam iguais ao arredondar para nove casas contam como repetidas. Para um salto, use duas batidas próximas.
- Não há limite próprio de pontos. Valem o de 1 MiB por pedido e o de 64 MiB por projeto salvo.
- `clear_automation` remove a curva inteira do parâmetro. Se não havia curva, responde `ok` e não cria passo de desfazer.
- No retrato, `automation` só aparece em canais com curva, e as curvas vêm em ordem alfabética de `param`. O evento de mudança traz o id da faixa ou `master` em `affectedIds` e a curva em `changes`.

O que a curva significa está em [docs/engenharia.md](../docs/engenharia.md).

## Velocidade do clipe

Um clipe pode tocar mais rápido ou mais devagar que o original, sem mudar o tom.

```json
{"op":"execute","command":{"kind":"set_clip_speed","clipId":"9a184892-70c3-4f95-a4e2-90568331e077","speed":0.963480963}}
```

- `speed` é quantas vezes mais rápido que o original o clipe toca, de 2/3 a 3/2. Fora disso, o pedido é recusado com `OutOfRange`. O modelo guarda nove casas decimais.
- `create_clip` aceita o campo opcional `stretch`, como `{"speed":0.963480963}`. No retrato, `stretch` só aparece em clipes com velocidade diferente de 1. `set_clip_speed` com 1 volta ao original.
- `sourceOffsetSamples` e `lengthSamples` continuam em amostras do original. O clipe é ouvido por `lengthSamples` ÷ `speed`, e é nesse tempo que os fades precisam caber.
- `set_clip_speed` não muda o início, o trecho nem os fades guardados. Se o clipe ficar mais curto que os fades, eles são reduzidos ao tocar, como ao aparar. Os outros comandos não mudam a velocidade, e `split_clip` e `duplicate_clip` a copiam.
- `split_clip` corta na amostra do original mais próxima do ponto pedido, a no máximo duas amostras dele. As duas partes ficam emendadas, sem perder nem repetir som. Um corte que deixaria uma parte sem som é recusado com `OutOfRange`.
- O clipe com velocidade diferente de 1 toca um arquivo que o app prepara sozinho e fica em silêncio até lá. Veja [Músicas em outra velocidade](#músicas-em-outra-velocidade).

`set_clip_pitch` guarda quantos semitons o clipe sobe ou desce, sem mudar o tempo. **O valor é guardado, mas ainda não se ouve:** o clipe continua no tom original.

```json
{"op":"execute","command":{"kind":"set_clip_pitch","clipId":"9a184892-70c3-4f95-a4e2-90568331e077","pitchSemitones":-1}}
```

- `pitchSemitones` é inteiro, de -2 a 2. Fora disso, o pedido é recusado com `OutOfRange`; com fração, com `WrongType`.
- No retrato, o campo só aparece quando não é 0. `set_clip_pitch` com 0 volta ao original. `create_clip` não o aceita.
- Os outros comandos não mudam o tom, e `split_clip` e `duplicate_clip` o copiam.

`set_clip_stem_levels` guarda o volume de cada parte separada (`vocals`, `drums`, `bass`, `other`) ao longo do clipe, em amostras da mídia original ([ADR 0016](../docs/adr/0016-musica-com-partes-separadas.md)). **O valor é guardado, mas ainda não se ouve.**

```json
{"op":"execute","command":{"kind":"set_clip_stem_levels","clipId":"9a184892-70c3-4f95-a4e2-90568331e077","stemLevels":{"drums":[{"sample":0,"db":0},{"sample":96000,"db":-120}]}}}
```

- Cada ponto tem `sample` (inteiro de `0` até a duração da mídia original, em amostras) e `db` (de `-120` a `12`, onde `-120` é silêncio). Entre dois pontos, o ganho segue uma reta.
- Antes do primeiro ponto e depois do último, vale o volume do ponto mais próximo. Parte sem pontos toca a `0 dB`.
- Até 1024 pontos por parte, em ordem estritamente crescente de `sample`, sem repetição. Parte desconhecida é recusada com `UnknownField` no contrato (ou `InvalidValue` no motor).
- No retrato, `stemLevels` só aparece quando alguma parte tem pontos. `{}` ou partes com lista vazia `[]` limpam os ajustes (e não criam passo de desfazer se nada mudar). `create_clip` não o aceita.
- `trim_clip`, `split_clip`, `duplicate_clip`, `set_clip_speed` e `set_clip_pitch` mantêm os pontos intactos, porque eles estão em amostras da mídia original.

A conta de onde um clipe começa e termina fica em `core/ClipTime.h`. Quem precisar dela usa `heardRange`.

## Ficha da transição

O projeto guarda uma ficha para cada troca de música: que clipes ela liga, de que jeito e por quanto tempo ([ADR 0009](../docs/adr/0009-transicao-entre-musicas.md)). Ela serve para mudar a troca depois. O som vem só dos clipes, dos fades e das curvas, e o motor ignora a ficha. Por isso os comandos dela não viram ferramenta do chat: mudar só a ficha não muda o que se ouve.

```json
{"op":"execute","command":{"kind":"set_transition_info","id":"5f0c2d7e-6a0b-4b0e-9a53-2f1d8c7b4e90","type":"bassSwap","fromClipId":"9a184892-70c3-4f95-a4e2-90568331e077","toClipId":"c1b7a3de-0f42-4d0c-8f5e-7d3a9b6e2c14","lengthBeats":16}}
```

- Um `id` novo cria a ficha. O `id` de uma ficha que existe muda aquela ficha, sem tirá-la do lugar na lista. O `id` de outro objeto é recusado com `DuplicateId`.
- `fromClipId` é o clipe da música que sai, e `toClipId`, o da que entra. Precisam ser dois clipes diferentes do projeto.
- `lengthBeats` é por quantas batidas da música que sai as duas soam juntas. Qualquer valor fora desta tabela é recusado com `InvalidValue`:

| `type` | Transição | `lengthBeats` |
| --- | --- | --- |
| `cut` | Corte seco | 0 |
| `fade` | Subida | 2, 4 ou 8 |
| `crossfade` | Crossfade | Mais que 0, inteiro ou com fração |
| `bassSwap` | Troca de graves | Mais que 0, inteiro ou com fração |

- Cada clipe sai por no máximo uma transição e entra por no máximo uma. Uma segunda ficha do mesmo lado é recusada com `InvalidValue`. Para trocar a ordem das músicas, remova as fichas que mudam e crie as novas no mesmo grupo.
- `remove_transition_info` recebe `transitionId` e tira só a ficha.
- Apagar um dos dois clipes, sozinho ou com a faixa, apaga a ficha no mesmo passo. Desfazer a devolve na mesma posição da lista.
- Ao dividir um clipe, a ficha da entrada fica na parte esquerda, e a da saída passa para a direita. Se o corte cai dentro da transição, a ficha sai, e os clipes e fades ficam. “Dentro” é o trecho em que os dois clipes soam juntos agora, que pode não ser mais o de `lengthBeats`. Na `fade`, é a passagem inteira, contada em batidas do projeto: a saída leva 3, 5 ou 10, e a subida, 3, 6 ou 12. Um corte exatamente na borda mantém a ficha.
- **Por enquanto**, um corte logo depois da Subida também pode tirar a ficha quando a próxima música é a mais lenta. A subida dura 3, 6 ou 12 batidas da música mais rápida, mas o projeto ainda não guarda o andamento de cada uma. As marcas de andamento ([ADR 0009](../docs/adr/0009-transicao-entre-musicas.md), PR 7) resolvem isso.
- Os outros comandos não mexem na ficha. Depois de mover, aparar ou mudar a velocidade ou o andamento, ela pode citar clipes que não se tocam mais. A cópia feita por `duplicate_clip` não ganha ficha.
- No retrato, `transitions` só aparece quando há alguma ficha. O evento de mudança traz as fichas criadas ou mudadas em `changes.transitions` e as apagadas em `changes.removed`, inclusive as que saíram com a faixa.

## Fila da Sala no projeto

O projeto guarda em `queue` todas as músicas da Sala, na ordem em que tocam, inclusive as que já tocaram ([ADR 0010](../docs/adr/0010-fila-da-sala.md)). Uma música entra na fila quando a pessoa a escolhe, antes de o arquivo ser lido. Qual toca agora não fica guardado: sai da posição da reprodução.

A Sala segue esta lista. Ela lê os arquivos que a pessoa escolheu, monta na mixagem cada entrada que já tem mídia e liga as duas, sempre em passos automáticos. Isso vale também para o que chega por comando:

- Uma entrada com mídia e sem clipe entra na mixagem sozinha, com o volume medido na importação.
- Uma entrada sem mídia sai da fila com um aviso, porque a Sala não sabe onde está o arquivo. Por isso, envie `add_to_queue` e `link_queue_entry` no mesmo grupo.
- Uma música movida para antes do que já tocou volta para depois.

```json
{"op":"execute","command":{"kind":"move_in_queue","entryId":"5f0c2d7e-6a0b-4b0e-9a53-2f1d8c7b4e90","afterId":"c1b7a3de-0f42-4d0c-8f5e-7d3a9b6e2c14"}}
```

Cada entrada tem:

| Campo | O que é |
| --- | --- |
| `id` | O lugar na fila, e não a música, porque a mesma música pode aparecer duas vezes |
| `fileName` | O nome do arquivo, nunca a pasta. Um nome com `/` ou `\` é recusado com `InvalidValue` |
| `fixed` | Se a pessoa escolheu este lugar. A ordem automática não mexe em uma música fixa |
| `mediaId` | A mídia. Falta enquanto o arquivo não foi lido |
| `clipId` | O clipe que toca a música. Falta enquanto ela não está na mixagem |
| `chosenTransition` | A transição que a pessoa escolheu para a entrada desta música: `type`, `beats` e `previousEntryId`. Falta enquanto o app escolhe sozinho |
| `replacesEntryId` | O `id` da entrada que já tocou e voltou para a fila como esta. Falta nas outras |

- `add_to_queue` recebe `id` e `fileName` e põe a música no fim. Para uma música que já tocou voltar, envie também `replacesEntryId`, com o `id` da entrada antiga, que continua na fila porque a mixagem guarda o que foi ouvido ([ADR 0014](../docs/adr/0014-musica-recolocada-na-fila.md)). Uma entrada fora da fila é recusada com `NotFound`. A própria entrada nova, ou uma que já foi substituída, é recusada com `InvalidValue`. A Sala deixa de mostrar a antiga entre as que já tocaram. O comando não confere se ela já tocou, porque só a Sala sabe disso.
- `move_in_queue` põe a entrada logo depois de `afterId` ou, sem ele, no começo. A música fica fixa, porque foi a pessoa que escolheu o lugar. Quem ordena a fila sozinho envia `"fixed":false`.
- `set_queue_shuffle` recebe `enabled` (booleano obrigatório) e guarda o modo aleatório em um passo de desfazer, mesmo com a fila vazia. O comando sozinho preserva a ordem. O projeto v1 só grava `queueShuffle` quando vale `true`. Sem esse campo, o modo está desligado.
- `set_queue_fixed` fixa ou solta a música sem tirá-la do lugar.
- `link_queue_entry` liga a entrada a `mediaId` e, se vier, a `clipId`. O que não veio deixa de valer: sem `clipId`, a entrada fica sem clipe. Ligar de novo troca a ligação. O clipe precisa tocar essa mídia, e cada clipe é de uma entrada só. O contrário é recusado com `InvalidValue`.
- `remove_from_queue` tira só a entrada. O clipe continua na mixagem.
- `set_chosen_transition` guarda a escolha em `entryId`, a música que entra, ou a troca ([ADR 0013](../docs/adr/0013-escolha-de-transicao.md)). Sem `chosenTransition`, apaga a escolha. `beats` segue as regras de `lengthBeats` da ficha, e `previousEntryId` precisa ser a entrada logo antes. O contrário é recusado com `InvalidValue`. A Sala usa a escolha ao montar a mixagem enquanto as duas músicas seguem juntas e ela couber entre elas. Senão, a troca é a automática, e a escolha fica guardada.
- Se as duas músicas se separarem, a escolha fica guardada e volta a valer quando elas se juntarem. Tirar da fila a música de `previousEntryId` apaga no mesmo passo as escolhas feitas para ela, e as entradas que as perderam vêm em `changes.queue`.
- Quando a entrada antiga sai da fila, a que a substituiu fica e perde `replacesEntryId` no mesmo passo. Ela também vem em `changes.queue`.
- Apagar o clipe, sozinho ou com a faixa, tira a entrada no mesmo passo. Se ela ficasse, a Sala montaria de novo o que a pessoa acabou de apagar. Para trocar o clipe de uma música e mantê-la na fila, envie antes `link_queue_entry` sem `clipId`, no mesmo grupo. A Sala monta de novo a entrada que continuar sem clipe.
- Ao dividir um clipe, a entrada fica com a parte esquerda. **Por enquanto**, apagar essa parte tira a música da fila, embora a direita continue tocando. Isso fica para quando o Estúdio existir.
- No retrato, `queue` só aparece quando há alguma música. O evento de mudança traz em `changes.queue` só as entradas criadas, mudadas ou movidas, e em `changes.removed` as que saíram.

## O que mudou em cada evento

Cada mudança do projeto gera um evento `projectChanged` com `projectId`, a nova `revision`, `canUndo`, `canRedo`, `affectedIds` e `changes`. `changes` leva o estado novo do que mudou desde a revisão anterior, para ninguém reler o projeto inteiro a cada movimento de um arraste. Um grupo, um desfazer ou um refazer é um evento só.

Neste exemplo, um clipe foi para o começo de outra faixa e voltou à velocidade original, outro clipe foi apagado, a primeira faixa perdeu a curva de volume e o master baixou 3 dB:

```json
{"removed":["00000000-0000-4000-8000-000000000005"],
 "masterVolumeDb":-3,
 "media":[],"tracks":[],"buses":[],"effects":[],
 "clips":[{"trackId":"00000000-0000-4000-8000-000000000003","index":0,"item":{
   "id":"00000000-0000-4000-8000-000000000004","mediaId":"00000000-0000-4000-8000-000000000001","startBeat":8,
   "sourceOffsetSamples":0,"lengthSamples":96000,"fadeInBeats":0,"fadeOutBeats":0}}],
 "curves":[{"targetId":"00000000-0000-4000-8000-000000000002","param":"volumeDb","points":[]}],
 "transitions":[],"queue":[]}
```

| Campo | O que traz |
| --- | --- |
| `removed` | Ids do que saiu do projeto. O que estava dentro de uma faixa ou de um barramento removido sai junto e não aparece aqui |
| `media`, `tracks`, `buses`, `effects`, `clips`, `transitions`, `queue` | Cada objeto novo, alterado ou que mudou de lugar: `item` é o objeto inteiro, e `index` é a posição dele na lista depois da mudança. `trackId` ou `targetId` (faixa, barramento ou `master`) diz de quem é a lista |
| `curves` | Cada curva de automação alterada, com todos os pontos. Sem pontos, a curva não existe mais |
| `queueShuffle` | Só aparece quando editado. Com `true`, acrescente o campo ao projeto. Com `false`, retire o campo |
| `tempo`, `masterVolumeDb` | Só aparecem quando alguém os edita |

Em `tracks` e `buses`, `item` traz só `id`, `name` e `mixer`. O que a faixa contém vem nas outras listas, e só o que mudou.

Um objeto também pode vir igual ao que era, quando a mesma edição o altera e o devolve ao estado anterior.

### Como montar o projeto

Só aplique `changes` sobre a revisão imediatamente anterior do mesmo projeto. Em qualquer outro caso, releia.

1. Tire das listas os objetos de `removed`, com tudo o que contêm, e também os que vêm nas listas do evento, onde quer que estejam.
2. Ponha cada `item` na posição `index` da lista dele, na ordem em que aparecem. Uma faixa ou um barramento que já existia mantém o que continha. Se for novo, ou se o id também estiver em `removed` porque ele foi refeito, começa vazio.
3. Troque as curvas citadas. Elas ficam em ordem alfabética de `param`, e um canal sem curva não tem `automation`.

**Sem `changes`, releia o projeto.** Isso acontece quando a mudança passa de 500 objetos, contando os removidos, como ao desfazer um grupo enorme, porque o evento poderia ficar maior que o próprio projeto. Acontece também quando ela tem um valor que o JSON não representa.

## Assinaturas

Cada `subscribe(notify, onError)` lê seu próprio retrato inicial, escuta os eventos e entrega em `project` o projeto completo e atual a cada revisão. Quem assina não precisa saber se ele veio de uma leitura ou de um evento. O projeto entregue nunca é alterado depois. Entre duas revisões consecutivas, cada faixa, clipe, efeito, curva, mixer ou lista que não mudou continua sendo o mesmo objeto, e a tela pode comparar por referência para não redesenhar à toa. São novos todos os objetos depois de uma releitura e o conteúdo de uma faixa ou de um barramento refeito com o mesmo id.

`read()` é independente. A assinatura ignora revisões repetidas ou atrasadas do mesmo projeto. Se `projectId` mudar, a revisão pode recomeçar em zero. Com o mesmo `projectId`, a revisão nunca pode diminuir enquanto a página estiver aberta: quem reabrir o mesmo projeto precisa continuar a contagem ou recarregar a página, senão as edições seguintes são ignoradas.

Uma troca de projeto, um salto de revisão, um evento sem `changes`, inválido ou que não encaixa no projeto, ou a volta do documento ao estado visível provocam nova leitura. Só há uma leitura em andamento por assinatura. Se chegarem eventos durante a leitura, o cliente confere se o retrato já os inclui. Para uma mesma revisão pendente, tenta mais uma vez se a resposta estiver atrasada. Se a leitura trouxer um projeto diferente do citado no evento, vale a leitura, porque o evento é de um projeto que já foi fechado. Falhas chegam a `onError` e o próximo evento pode retomar a atualização. A função devolvida por `subscribe` cancela os ouvintes e descarta respostas pendentes.

O JUCE verifica a visibilidade do próprio componente, que pode mudar sem aviso do documento. Quando o componente está oculto, o app guarda o último evento e o envia ao reaparecer. Se só um se acumulou, ele é aplicado como qualquer outro. Se foram vários, o salto de revisão aciona a releitura.

## Trabalhos longos

Uma operação longa, como importar ou exportar, é um trabalho ([ADR 0006](../docs/adr/0006-operacoes-longas-como-trabalhos.md)). O `JobManager`, em `core/`, executa os trabalhos fora da thread de mensagens.

```json
{"op":"startJob","job":{"kind":"self_test","steps":10,"stepMs":20,"fail":false}}
```

- `startJob` valida os parâmetros e responde na hora com `jobId`, ou com um erro, sem ter começado nada.
- `listJobs` devolve os trabalhos ativos e os 50 terminados por último, com `jobsRevision`. Uma falha mais antiga que isso não aparece para a página que recarregou.
- `cancelJob` é só um pedido. Cancelar um trabalho que já terminou, ou que já não pode parar, responde `ok` e não muda nada.
- O evento `jobChanged` leva sempre o trabalho inteiro. Todo trabalho termina uma única vez, em `done`, `failed` ou `cancelled`.

`subject`, quando vem, diz em que música o trabalho mexe (`mediaId`) e em que velocidade (`speed`), desde a fila e também na falha. Por enquanto só `stretch_media`, `measure_media` e `separate_stems` o preenchem, e só o primeiro traz `speed`.

`revision` cresce a cada mudança de qualquer trabalho. Ela não tem relação com a revisão do projeto. Ignore um evento com revisão menor ou igual à que você já tem desse trabalho. `cancellable` fica falso quando o cancelamento já foi pedido ou não teria mais efeito.

Na interface, `subscribeJobs(notify, onError)` cuida disso: lê a lista ao começar e ao voltar a ficar visível, junta os eventos e entrega a lista inteira. Uma página que recarregou recupera assim os trabalhos ativos.

O resultado que edita o projeto entra por `executeGroup`, como um passo de desfazer, e espera o arraste em andamento terminar. Só a leitura que a Sala pede entra como passo automático, porque o passo da pessoa foi pôr a música na fila. Quem trocar o projeto aberto precisa chamar `JobManager::projectReplaced`: os trabalhos que iam editar o projeto anterior falham com `SessionChanged`, e os que só leem continuam.

Para importar, envie `{"op":"startJob","job":{"kind":"import_media","path":"C:/Musicas/faixa.mp4"}}` com o caminho absoluto do arquivo local. A pasta de destino vem do projeto. Use `cancelJob` com o `jobId` enquanto `cancellable` for verdadeiro. A conclusão em `jobChanged` traz `result.mediaId` e `result.warning` (vazio quando não há aviso). Se apenas parte do áudio puder ser lida, mostre o aviso mesmo em `done`. Em `failed`, use `error.code` e `error.message`.

A mídia guarda o caminho relativo do WAV, o hash do original e, quando disponíveis, `title` e `artist`. Projetos antigos podem omitir esses campos. A de um mashup feito pelo app guarda também a [receita](#mashup) dele. Desfazer mantém o WAV para permitir refazer.

O tipo `analyze_media` está em [Análise das músicas](#análise-das-músicas), `stretch_media`, em [Músicas em outra velocidade](#músicas-em-outra-velocidade), e `separate_stems`, em [Voz e instrumentos separados](#voz-e-instrumentos-separados). `measure_media` aparece na lista, mas ninguém o pede: o app o começa sozinho, para as [barras](#som-por-faixa-para-as-barras).

O tipo `self_test` só existe para testar o caminho completo. No uso normal, o app o recusa com `JobUnavailable`.

### Como acrescentar um tipo de trabalho

1. No esquema, crie o pedido e o resultado com o mesmo `kind.const` e acrescente-os a `JobRequest`, `JobResult` e `JobKind`.
2. Em `JobManager.h`, acrescente os tipos correspondentes, e em `CommandBridge.cpp`, as conversões. Os códigos de erro novos entram no mesmo `ErrorCode`.
3. Em `prepare`, valide os parâmetros e copie o retrato do projeto. O corpo do trabalho nunca usa o `CommandBus`.
4. No corpo, consulte `cancelRequested()` com frequência. Chame `enterFinalStage()` antes do primeiro efeito que não dá para remover e apague o que criou ao desistir. Se a edição depende de como o projeto estiver quando o trabalho acabar, como o lugar de um mashup na fila, acerte os comandos em `beforeEdit`, que roda na thread de mensagens logo antes deles e também pode recusar.
5. Trabalho pesado que ninguém está esperando usa `background`: roda um por vez, em uma thread de prioridade baixa, sem ocupar as duas dos outros trabalhos. Se a música vai precisar do resultado logo, marque também `urgent`: ele roda em outras duas threads de prioridade baixa, no máximo dois ao mesmo tempo, e não espera as análises. Se leva minutos, como separar uma música em stems, use `lengthy`: ele tem uma terceira thread de prioridade baixa, também um por vez, e nada mais espera por ele. Se o resultado pode já estar pronto, ponha a conferência em `tryFirst`: ela roda antes, em `background`, e só sem resposta o mesmo trabalho volta a `queued` e espera a vez na fila demorada. Se foi o app que começou sozinho, marque `automatic`, para ele ficar atrás do que alguém pediu. `JobManager::runFirst` muda a ordem dos que esperam sem trocar o id deles, e só os indispensáveis passam à frente do que alguém pediu. Se parar no meio não estraga nada, marque `canStartOver`: um trabalho que não pode esperar toma a vez dele, e ele volta a `queued`, com o mesmo id e o mesmo progresso, para recomeçar depois. Isso acontece no máximo uma vez com cada trabalho.

## Análise das músicas

O app analisa cada música em segundo plano: depois de toda importação que dá certo e, ao abrir um projeto, as que ele já tem. Uma música já analisada volta do cache, sem repetir a conta. A análise não faz parte do projeto: não muda a revisão nem entra no desfazer.

```json
{"op":"readAnalysis","mediaId":"9a184892-70c3-4f95-a4e2-90568331e077"}
```

A resposta traz `analysis`, com `state`:

| `state` | Significa | Vem junto |
| --- | --- | --- |
| `pending` | Na fila ou em andamento | `jobId`, para acompanhar em `jobChanged` ou cancelar |
| `ready` | Pronta | `summary` |
| `failed` | Não deu certo | `error`: `MediaUnreadable` (o áudio não abre) ou `AnalysisUnavailable` (falta parte da instalação) |
| `none` | Cancelada, ou de uma mídia que não veio por `import_media` | |

O resumo tem a duração e a taxa do áudio e:

- `bpm` e `beatsPerBar`, ausentes quando não há batida ou compasso para medir;
- `beatPattern`, o quanto dá para confiar na batida: `steady` (firme), `tempo_changes` (muda de velocidade), `long_gap` (firme, com um trecho longo fora dela) ou `no_clear_beat` (sem batida clara). `steadyShare` é a parte da música na velocidade principal, de 0 a 1;
- `key`, ausente quando não há tom: nota (`tonic`), `mode`, código Camelot e `matches`, os códigos que combinam com ele (RF-18). Duas músicas combinam quando o `camelot` de uma está nos `matches` da outra. `agreement` diz que parte da música confirma o tom.

Batidas, primeiros tempos, blocos e energia são centenas de números, então só vêm para um intervalo, em amostras do WAV importado:

```json
{"op":"readAnalysis","mediaId":"9a184892-70c3-4f95-a4e2-90568331e077","range":{"startSample":0,"endSample":480000}}
```

`detail` traz tudo o que **começa** no intervalo, sem contar o fim. Cada bloco é `[início, fim]` e cada ponto de energia é `[início, dBFS]`, um a cada 500 ms.

Para tentar de novo, ou depois de trocar o arquivo no projeto, use `{"op":"startJob","job":{"kind":"analyze_media","mediaId":"…"}}`. O arquivo é conferido de novo, e o pedido passa na frente das análises que o app começou sozinho. Trocar o arquivo sem pedir só é percebido quando o projeto abre de novo. Cancelar mantém o que já se sabia da música.

## Som por faixa, para as barras

`readSpectrum` traz a força do som de uma música em cada barra da Sala (RF-30), para um intervalo em amostras do WAV importado:

```json
{"op":"readSpectrum","mediaId":"9a184892-70c3-4f95-a4e2-90568331e077","range":{"startSample":0,"endSample":1440000}}
```

A resposta traz `spectrum`, com `state`:

| `state` | Significa |
| --- | --- |
| `ready` | Pronta, com os campos abaixo |
| `pending` | A caminho. Peça de novo daqui a pouco, no máximo uma vez por segundo |
| `none` | Não deu para medir. A música toca igual, e não adianta insistir |

```json
{"mediaId":"9a184892-70c3-4f95-a4e2-90568331e077","state":"ready","stepsPerSecond":30,"firstStep":0,
 "edgesHz":[30,48,67,"…",16000],"unitDb":0.3,"levels":"<base64>"}
```

- `levels` tem um byte para cada barra, da mais grave à mais aguda, passo depois de passo. O byte vezes `unitDb` dá os dB acima do silêncio.
- A barra `b` vai de `edgesHz[b]` a `edgesHz[b + 1]`. Não conte com um número fixo de barras: ele é o tamanho de `edgesHz` menos 1.
- O passo `n` é o som em volta do segundo `n / stepsPerSecond` do arquivo. `firstStep` é o primeiro da resposta. Vêm os passos que caem dentro do intervalo, sem contar o fim, então pedaços vizinhos se encaixam. Depois do fim da música, `levels` vem vazio.
- Peça uns 30 s por vez, cerca de 58 KB. A posição é a do **arquivo original**: em um clipe com outra velocidade, quem desenha converte a posição que está tocando.
- Volume, fades, graves presos e velocidade não entram na medida.

Na página, `createSpectrum(client, mediaId, sampleRate)`, em `ui/spectrum.ts`, cuida disso. A cada desenho, `at(amostra)` devolve os dB de cada barra naquele ponto, ou nada enquanto eles não chegam. Ela lê 30 s por vez, 10 s antes de precisar, e não pede de novo o que já tem. A amostra é a do arquivo original: `fileSample(clipe, amostra)` a calcula a partir da posição no projeto, do começo do clipe e da velocidade dele. Antes do começo do clipe a música é silêncio, então quem desenha não usa essa conta ali.

O primeiro pedido de uma música que ainda não tem a medida é o que a começa, à frente das outras que esperavam. Nada disso muda a revisão nem entra no desfazer.

## Músicas em outra velocidade

Um clipe com velocidade diferente de 1 toca de um arquivo preparado antes, e fica em silêncio enquanto ele não está pronto. O preparo começa sozinho, pela música que toca antes, e não muda a revisão nem entra no desfazer. Quando ele termina, a música entra no lugar certo, também com o som tocando. Sem o motor de som, o app não prepara nada e recusa `stretch_media` com `JobUnavailable`.

Cada preparo é um trabalho `stretch_media`. Para saber o que está na fila, quanto falta e o que falhou, acompanhe `jobChanged` ou `listJobs` e use `subject` para achar a música:

```json
{"id":"0b8f7c55-3f0e-4e0c-9d0c-2f8f4f3f9a11","revision":12,"kind":"stretch_media","subject":{"mediaId":"9a184892-70c3-4f95-a4e2-90568331e077","speed":0.963480963},"state":"running","cancellable":true,"progress":0.4}
```

- `cancelled` nem sempre veio da pessoa: o app cancela o preparo quando a velocidade muda, a música sai do projeto ou já foi ouvida.
- Em `failed`, `error` traz `MediaUnreadable` (o áudio da música sumiu, está cortado ou mudou durante o preparo) ou `MediaWriteFailed` (não deu para guardar, em geral por falta de espaço). O resto da mixagem continua.
- O app não repete sozinho o que falhou ou foi cancelado pela pessoa. Para tentar de novo, use `{"op":"startJob","job":{"kind":"stretch_media","mediaId":"…","speed":0.963480963}}`, com os valores de `subject`. Se o preparo já está na fila ou em andamento, a resposta traz o `jobId` dele. Se nenhum clipe toca a música nessa velocidade, a resposta é `NotFound`.
- Uma música que já foi ouvida pode ser preparada de novo quando a posição volta. O trabalho aparece outra vez, com outro id.

## Voz e instrumentos separados

`separate_stems` separa uma música do projeto em voz, bateria, baixo e o resto (RF-21). Leva minutos, em segundo plano e uma música por vez.

```json
{"op":"startJob","job":{"kind":"separate_stems","mediaId":"9a184892-70c3-4f95-a4e2-90568331e077"}}
```

- A resposta traz `jobId`. O progresso, o fim e o cancelamento são os de todo trabalho, e `subject.mediaId` diz qual é a música.
- Pedir de novo uma música que está na fila ou em andamento devolve o `jobId` do trabalho que já existe. Se ela já está separada, vem um trabalho novo, que confere os arquivos e termina sem separar de novo, mesmo com outra música sendo separada. Se os arquivos sumiram, esse mesmo trabalho volta a `queued` e separa a música quando chegar a vez dela.
- Sem o modelo da separação neste computador, o trabalho começa e termina em `failed`, com `JobUnavailable`. Uma música que já foi separada não precisa dele. Se `mediaId` não está no projeto, `startJob` responde `NotFound`.
- Na recusa e em `failed`, `error.message` traz uma frase pronta para a pessoa. Mostre essa frase, porque a que vem só de `error.code` é geral demais. Os códigos em `failed` são `JobUnavailable` (falta algo ao separador neste computador, ou ele é de outra versão do app), `MediaUnreadable` (o áudio não abre ou mudou), `MediaWriteFailed` (falta espaço, ou o disco do projeto não serve) e `InternalError` (faltou memória, ou outra falha).
- Separar não edita o projeto: não muda a revisão, não entra no desfazer e não deixa nada por salvar. Trocar de projeto ou fechar o app cancela o que estiver em andamento.

### O modelo da separação

O separador precisa de um modelo de 84 MB, que é só para uso pessoal e de pesquisa ([ADR 0015](../docs/adr/0015-stems-com-demucs.md)). Ele não vem com o app: a pessoa aceita o aviso uma vez, e o app o baixa do endereço oficial para este computador. O projeto não guarda nada disso.

`{"op":"readStemModel"}` responde com `stemModel`:

```json
{"state":"missing","accepted":false,"downloadBytes":84141911}
```

- `state` é `missing`, `downloading` (com o `jobId` do download) ou `ready`. Só com `ready` dá para separar uma música que nunca foi separada. Sem o modelo, `separate_stems` termina em `failed`, com a frase para a pessoa.
- Antes de cada separação, o app confere o modelo inteiro. Se for outra coisa, ele o apaga e `state` volta a `missing`. Se o modelo está certo e a separação falha por outro motivo, `state` continua `ready`, porque baixar de novo não ajudaria.
- Com `accepted` falso, mostre o aviso antes. Se a pessoa aceitar, envie `{"op":"startJob","job":{"kind":"download_stem_model","accepted":true}}`. O app guarda o aceite, e daí em diante o pedido vai sem `accepted`. Se ela recusar, não envie nada: o aviso volta na próxima vez.
- Sem o aceite, o app recusa o download com `JobUnavailable` e não acessa a internet.
- O progresso, o fim e o cancelamento são os de todo trabalho. Pedir de novo durante o download devolve o mesmo `jobId`. Para tentar de novo depois de um erro ou de um cancelamento, repita o pedido.
- O arquivo só vale depois de conferidos o tamanho e o SHA-256. Em `failed`, mostre `error.message`, que diz o que fazer.

Na tela, `prepareStemModel` (`ui/stemModel.ts`) faz essa sequência e abre o aviso (`StemModelQuestion`) quando é preciso. Chame antes de `separate_stems`.

## Transporte

Tocar, pausar, parar e saltar não mudam o projeto: não passam pelo barramento nem entram no desfazer. São operações próprias, como os trabalhos, e cada resposta traz `transport` com o estado (`stopped`, `playing` ou `paused`), a próxima amostra a tocar (`sample`, em amostras do projeto), a taxa do projeto (`sampleRate`) e `output`.

```json
{"op":"seek","sample":96000}
```

- `play`, `pause`, `stop`, `seek` e `readTransport` respondem com o estado depois da operação. Na pausa, `sample` é o ponto que foi ouvido por último.
- Sem saída de som, `output` vale `unavailable` e `play` é recusado com `AudioUnavailable`. Quando uma placa aparece, a saída abre sozinha e `output` passa a `ready`.
- Se o motor não conseguir carregar o projeto (por exemplo, um clipe depois de 48 horas), `output` vale `unavailable` e `play`, `pause`, `stop` e `seek` são recusados com `InternalError` até uma mudança que ele aceite, como desfazer.
- Não há evento de posição. Para acompanhar a reprodução, a tela chama `readTransport` no ritmo de que precisa, no máximo cerca de 30 vezes por segundo.
- Sem sessão de reprodução, inclusive quando o motor não abriu no app, essas operações são recusadas com `AudioEngineUnavailable`.

Para montar uma passagem entre duas músicas bastam os comandos de sempre: duas faixas, um clipe em cada uma e `set_clip_fades` para o fim do primeiro e o começo do segundo. O início do clipe é em batidas e a duração em amostras. Clipes sobrepostos se somam.

## Sala

O C++ monta a mixagem da Sala e manda o estado pronto para desenhar ([ADR 0010](../docs/adr/0010-fila-da-sala.md)). A tela não junta projeto, análises e trabalhos: mostra o que chega e pede as ações. Sem motor de som o app não tem Sala, e estes pedidos são recusados com `Unavailable`.

```json
{"op":"room","action":{"kind":"moveSong","songId":"s4","afterId":"s3"}}
```

| `action.kind` | O que faz | Campos |
| --- | --- | --- |
| `play`, `pause` | Toca e pausa | |
| `next` | Passa para a próxima música. Com o som pausado, ele volta | `change`: `cut` ou `transition` (sem ele, `transition`); opcionais `type` (`cut`, `fade`, `crossfade` ou `bassSwap`) e `beats` (exige `type`, e `change` não pode contradizer `type`) |
| `previous` | Volta ao começo de uma música, tocando ou em pausa: durante uma troca, a que está saindo; depois dos primeiros 3 s, a que toca; antes disso, a anterior. Na primeira, o começo dela. Não entra no desfazer | |
| `playSong` | Toca uma música da fila agora. Ela vai para a frente, e as que estavam antes ficam logo depois | `songId` e `change`; opcionais `type` (`cut`, `fade`, `crossfade` ou `bassSwap`) e `beats` (exige `type`, e `change` não pode contradizer `type`) |
| `addSongs`, `addFolder` | Abre a escolha de músicas ou de uma pasta | |
| `addDragged` | Recebe os arquivos que a pessoa está arrastando. A página não vê o caminho deles, então envia este pedido quando o arraste entra nela | |
| `moveSong` | Muda uma música de lugar na fila | `songId` e `afterId`, a música que fica logo antes dela. Sem `afterId`, ela vira a próxima |
| `requeueSong` | Põe de volta na fila uma música de `played`, em um passo do desfazer. Ela volta como uma entrada nova, e o que já se ouviu fica na mixagem ([ADR 0014](../docs/adr/0014-musica-recolocada-na-fila.md)) | `songId` e `afterId`, a música que fica logo antes dela, que pode ser a que toca. Sem `afterId`, ela vai para o fim ou, com o aleatório ligado, para um lugar sorteado |
| `removeSong` | Tira uma música da fila | `songId` |
| `editSongInfo` | Muda o nome e o autor que aparecem, em um passo do desfazer, sem mexer no arquivo. Vale para a que toca, as próximas e as que já tocaram, e para todas as entradas da mesma mídia | `songId`, `title` (vazio mostra o nome do arquivo) e `artist` (vazio apaga o autor) |
| `retryNotice`, `dismissNotice` | Tenta de novo o que o aviso conta, ou fecha o aviso | `noticeId` |
| `acceptSuggestion` | A música sugerida vira a próxima, em um passo do desfazer | `suggestionId` |
| `dismissSuggestion` | Tira a sugestão. Não vem outra até a próxima música começar | `suggestionId` |
| `setSuggestions` | Liga ou desliga as sugestões até fechar o app | `on` |
| `editTransition` | Abre o editor da transição que leva a uma música da fila, no lugar do que estava aberto | `songId` |
| `cancelTransition` | Fecha o editor sem mudar nada | |
| `applyTransition` | Muda tipo e duração juntos, em um passo do desfazer, e fecha o editor | `editorId` e `transition`, com `type` e `beats` |
| `setOrderWaits` | Escolhe se a ordem automática espera o editor aberto | `on` |
| `setShuffle` | Liga ou desliga o modo aleatório, em um passo do desfazer. Ligar sorteia na hora as músicas livres, e desligar traz a ordem automática de volta. Pedir o que já está valendo não muda nada | `on` |
| `chooseMashup` | Abre a escolha das duas músicas de um mashup | |
| `makeMashup` | Faz uma música nova com a voz de uma e a base de outra ([ADR 0016](../docs/adr/0016-musica-com-partes-separadas.md)). Pode levar até dois minutos | `voiceId`, da música que toca ou de uma que ainda vai tocar, e `baseId`, de uma que ainda vai tocar. `voiceEndSeconds` e `short` são opcionais e dizem [até onde a voz vai](#mashup) |
| `cancelMashup` | Fecha a escolha ou interrompe o preparo. Nada dele fica no projeto | |

`readRoom` devolve o estado em `room`. Toda ação aceita também o devolve, já mudado. O evento `roomChanged` leva o mesmo objeto inteiro a cada mudança. Neste exemplo, uma música já tocou, outra dá lugar à seguinte e uma quarta está sendo lida:

```json
{"revision":12,
 "blocked":{"next":"A troca já começou."},
 "playback":{"state":"playing","song":{"id":"s1","name":"Maré","artist":"Nina Sul","seconds":237,"bpm":120.5},"startSample":9456000,"endSample":20832000,"changeSample":20688000,
   "sound":{"mediaId":"m1","startSample":9456000,"sourceOffsetSamples":48000,"speed":1,"volume":[[20688000,-3.5],[20832000,-120]]},
   "mix":{"to":{"id":"s2","name":"Lume"},"type":"crossfade","startSample":20688000,"endSample":20832000,
     "sound":{"mediaId":"m2","startSample":20700000,"sourceOffsetSamples":96000,"speed":0.963,"volume":[[20700000,-120],[20832000,-6.25]],
       "bass":{"belowHz":180,"points":[[20750000,-48],[20774000,0]]}}}},
 "played":[{"id":"s0","name":"Cais","seconds":200},{"id":"s6","name":"Vento","blocked":"Por enquanto, a fila aceita até 100 músicas."}],
 "queue":[
   {"id":"s3","name":"Brisa","seconds":232,"ready":true,"replacesId":"s7","blocked":"A troca para esta música já vai começar.","playBlocked":"A troca já começou."},
   {"id":"s4","name":"pulso.mp3","ready":false,"playBlocked":"Esta música ainda está sendo lida.","reading":{"progress":0.42}},
   {"id":"s5","name":"farol.wav","ready":false,"playBlocked":"Esta música ainda está sendo lida."}],
 "notices":[
   {"id":"n1","tone":"error","text":"Farol.wav não abriu.","actions":["retry","dismiss"]},
   {"id":"n2","tone":"warning","text":"3 músicas não couberam na fila.","actions":["dismiss"]}],
 "suggestionsOn":true}
```

- `id` é do lugar na fila, não do arquivo, que pode estar nela duas vezes. `seconds` e `bpm` faltam enquanto o app ainda não os conhece.
- `playback` traz a música que toca, ou a primeira que vai tocar, e falta enquanto nenhuma está pronta. `mix` só existe durante uma troca. `queue` é o que vem depois: de `song` ou, durante a troca, de `mix.to`.
- `startSample` e `endSample` de `playback` dizem onde a música começa e onde ela deixa de ser ouvida, em amostras do projeto. O fim não faz parte dela e pode vir antes do fim do arquivo, porque a música seguinte cobre o resto. A barra da música vai só até aí. Depois de “Próxima” o fim chega mais cedo, e pular para antes do ponto em que ela foi pedida devolve o fim de antes.
- `changeSample` diz onde começa a troca para a música seguinte, ou é igual a `endSample` quando não há outra. Em uma troca no ritmo, isso pode ser 8 segundos ou mais antes do fim. Em uma subida (`fade`), a música atual começa a baixar antes de a próxima entrar, e `changeSample` é o começo da descida. Durante a troca, é igual a `mix.startSample`. A barra não deixa pular para os 2 segundos antes dele, porque ali a troca já não pode mudar.
- `sound` diz o que se ouve de cada uma das duas, para desenhar junto com o som: que parte do arquivo e com que força. Veja [O que se ouve de cada música](#o-que-se-ouve-de-cada-música).
- `played` traz as músicas que vieram antes de `playback.song`, na ordem em que tocaram: a última da lista é a mais recente. Falta enquanto nenhuma tocou. Durante a troca, a que está saindo ainda não entra. Uma que voltou para a fila sai daqui. `blocked` diz por que `requeueSong` não pode pôr aquela música de volta agora: a fila está cheia.
- `replacesId` só vem na música da fila que voltou de `played`, com o `id` que ela tinha lá. A tela acha por ele a linha nova.
- `automaticOrder` vem como `true` quando o app escolhe a ordem da fila, e a tela mostra “Ordem automática” ao lado do título dela. Sem ele e sem `shuffle`, as músicas ficam na ordem em que chegaram. A música que a pessoa mudou de lugar fica onde foi posta, mas o estado não diz quais são, porque a tela não mostra nenhum sinal nelas.
- `shuffle` vem como `true` com o modo aleatório ligado, e a tela mostra “Aleatório” no mesmo lugar. Nunca vem junto com `automaticOrder`.
- `suggestionsOn` diz se o app sugere a próxima música a quem arruma a fila à mão. Começa ligado, e desligar vale até fechar o app.
- `suggestion` é essa sugestão, e falta assim que deixa de valer: `{"id":"g1","song":{"id":"s3","name":"Lume"},"transition":{"type":"bassSwap","beats":32,"seconds":16},"reason":"Mesma velocidade."}`. `id` é da sugestão, e não da música, que já está na fila. `transition` é só para ler: `beats` conta as batidas em que as duas soam juntas, e `seconds`, a passagem inteira. Nada muda no projeto até a pessoa aceitar. Aceitar uma que já venceu é recusado com “Esta sugestão não vale mais.”, e dispensar uma antiga não faz nada. As três ações são só da pessoa: a IA não tem ferramenta para elas.
- `transition` de uma música da fila diz como a anterior leva a ela: `{"type":"fade","beats":4,"seconds":3}`. Falta enquanto uma das duas ainda não está na mixagem ou não foi analisada, e quando já não dá tempo de escolher.
- `transitionBlocked` diz por que não vai haver `transition` para escolher: a troca já vai começar ou a análise falhou. Sem ele e sem `transition`, com `ready: true`, o app ainda está preparando, e a tela mostra “Preparando transição…”.
- `editor` é a transição que a pessoa está mudando. Veja [Editor de transição](#editor-de-transição).
- `output` traz o volume do app, como em `{"output":{"volumeDb":-5.81,"muted":false}}`, e falta quando o app não sabe mudá-lo. Veja [Volume do app](#volume-do-app).
- `reading` só aparece na música cujo arquivo está sendo lido agora, uma por vez. `progress` vai de 0 a 1 e falta (`"reading":{}`) enquanto não dá para saber quanto falta. Com `ready: false` e sem `reading`, a música espera a vez.
- **Como trocar:** com `cut`, a música atual para na hora e a outra começa do primeiro som dela, na velocidade original. Com `transition`, as duas tocam juntas a partir do próximo compasso, daqui a 2 a 4 segundos. Sem batida confiável, ou sem o arquivo na velocidade certa a tempo, a troca é a de 3 segundos. Antes de a primeira música tocar, as duas formas começam a escolhida na hora.
- `playBlocked` diz por que `playSong` não pode tocar aquela música agora, nas duas formas. O `blocked` da música é outra coisa: fala de mudar de lugar e de tirar da fila. Tocar uma música do meio é um passo do desfazer. Tocar a que já é a próxima é o mesmo que `next`, e não entra no desfazer.
- `blocked` diz por que `play`, `next`, `undo` ou `redo` não pode acontecer agora. Sem o motivo, pode. Desfazer e refazer são os pedidos `undo` e `redo` de sempre.
- **Posição:** não vem no estado, que não muda enquanto a música anda. Leia `sample` com `readTransport`: a posição na música é (`sample` − `startSample`) ÷ `sampleRate`.
- **Progresso da leitura:** entre um estado e outro, ele chega no evento `roomReading`, no máximo dez vezes por segundo: `{"revision":12,"songId":"s4","progress":0.43}`. Ele é pequeno porque a fila pode ter cem músicas. Troque só o `progress` daquela música, e só se `revision` for a do estado que você tem. Se não for, ignore: o próximo vem logo. A página escondida perde esses eventos. Ao reaparecer, ela pede `readRoom` e, se o estado vier com o mesmo número, aproveita só o progresso dele. O anel nunca volta para trás.
- **Ordem de chegada:** a resposta de uma ação e o evento podem chegar trocados. `revision` cresce a cada mudança, inclusive de uma sessão para outra com o app aberto, então ignore um estado com número menor ou igual ao que você já tem. Ela não tem relação com a revisão do projeto.
- **Recusas:** aqui `error.message` já vem pronta para a pessoa ler, em português, ao contrário das outras operações. `error.path` é `action`, e nada mudou. Um pedido fora do formato é a exceção: a mensagem dele é para quem programa.
- **Escolher músicas:** a resposta só vem quando a pessoa termina, com `room`, com `cancelled: true` se ela desistiu ou com `NotFound` se não havia nenhuma música no que ela escolheu. Pode haver mais de um pedido esperando, como soltar músicas enquanto uma pasta grande ainda é lida, e cada um recebe a sua resposta. Depois disso as músicas são lidas uma de cada vez, e o que não abrir vira um aviso.

### Mashup

`mashup` acompanha um mashup por vez, da escolha das músicas até ele entrar na fila. Falta quando não há nenhum. Durante a escolha:

```json
{"kind":"choosing","pairs":[{"voiceId":"s1","baseId":"s2","reason":"Mesmo ritmo e tom."}]}
```

E durante o preparo:

```json
{"kind":"making","voice":"Maré","base":"Lume","step":"separating","progress":0.42}
```

- `pairs` traz até quatro pares que combinam: primeiro os de músicas vizinhas na fila e depois os melhores dos outros, em que a base muda de lugar. Entre as vizinhas, vêm antes os pares em que a voz não muda de tom, e cada grupo segue a ordem da fila. Muda quando mais uma música é analisada, quando a fila muda e quando a música que toca passa do ponto em que o mashup caberia. O par que já tem um mashup na fila não aparece, e volta se esse mashup sair dela. O par invertido é outro. Nenhum par usa um mashup como voz ou base. Vazio quer dizer que não há par para propor. A pessoa pode escolher outro: `makeMashup` diz se ele serve.
- `mashups` traz os ids das músicas da Sala que já são mashups, para a página não as oferecer na escolha. Falta quando não há nenhuma.
- **Recusa:** `makeMashup` recusa na hora, antes de separar, a mesma música dos dois lados, um mashup como voz ou base, a que ainda não foi lida ou analisada, o par que não combina, as vizinhas que já têm um mashup entre elas, o par com um mashup de mesma voz e mesma base que toca ou ainda vai tocar (#595), a voz que já passou do ponto do mashup ou que já continua em outro, a base que já tocou, que está para começar ou que já vem de outro mashup, o fim escolhido que não deixa 20 s, e qualquer par se o app não tem o separador. Uma recusa não muda a fila. `error.message` traz o motivo, pronto para a pessoa, e a escolha continua aberta.
- `step` é `separating` enquanto o app separa a voz e os instrumentos do trecho que toca de cada música, menos de um minuto para cada trecho que nunca foi separado, e depois `building`, enquanto ele monta a música nova. O app separa primeiro o fim da voz, ou os 30 s antes de `voiceEndSeconds`. Se ninguém canta ali, separa mais, até achar canto ou acabar a música. `progress` soma tudo, vai de 0 a 1 e nunca volta.
- **Fim:** `mashup` some e vem um aviso em `notices`. No de sucesso, `tone` é `success` e `undo` aparece em `actions` enquanto o pedido `undo` tirar da fila exatamente aquele mashup. Quem falha ou é cancelado oferece `retry`, que refaz o mesmo par e aproveita o que já foi separado. As exceções são a voz em que ninguém canta, o mashup que ficou pronto tarde, o de duas músicas que se separaram e o que encontra outro do mesmo par na fila, porque o mesmo par daria no mesmo.
- **Lugar:** o mashup entra sempre entre as duas músicas e as liga (#536): a voz continua de onde estava, sobre a base da música seguinte, que depois continua de onde essa base parou. Se a base não vem logo depois da voz, ela vai para lá na hora do pedido, em um passo próprio do desfazer, e leva junto as músicas que outros mashups ligam a ela. Entrar entre as duas é outro passo, com o lugar fixo para a ordem automática. Se a primeira música passar desse ponto durante o preparo, o mashup fica de fora e o aviso diz por quê. Também fica de fora, com aviso, se as duas deixarem de ser vizinhas durante o preparo (#595). Só um pedido as separa nesse tempo: a ordem automática e o aleatório as mantêm juntas.
- **Até onde a voz vai:** sem nada no pedido, o app escolhe um trecho de 20 a 30 s perto do fim da música da voz. `voiceEndSeconds` é um ponto do arquivo dela, em segundos, como o de uma linha da letra sincronizada: o mashup termina ali ou no último compasso antes. `short` pede o mais curto que ainda serve, perto de 20 s. Tentar de novo mantém os dois.
- **Emendas:** entre o mashup e as duas músicas ao lado não há transição, porque o som continua. As duas entradas da fila vêm sem `transition`, e `transitionBlocked` diz isso à pessoa. A transição que ela tinha escolhido entre as duas músicas volta se o mashup sair dali.
- **Receita:** a mídia do mashup, em `readProject` e nos eventos de mudança, diz em `mashup` do que ele foi feito:

  ```json
  {"voice":{"mediaId":"m1","startSample":480000,"endSample":1632000},"base":{"mediaId":"m2","startSample":96000,"endSample":1248000},"voiceSpeed":1,"voiceSemitones":-1,"voiceVolumeDb":3.5,"baseVolumeDb":0,"bridge":true}
  ```

  - `voice` e `base` são os trechos das duas músicas, em amostras do arquivo de cada uma. `endSample` já fica de fora.
  - `voiceSpeed` e `voiceSemitones` dizem o que mudou na voz para ela seguir a base, que toca na velocidade e no tom da própria música.
  - `voiceVolumeDb` e `baseVolumeDb` dizem quantos dB cada parte ficou mais alta do que na própria música.
  - `bridge` marca o mashup feito para tocar entre as duas músicas (#536). Em outro lugar da fila, ele é uma música como as outras. Todos os novos vêm com `true`. Os que o app fez para o fim da fila, até 31/12/2026, vêm com `false` e continuam tocando onde estão.
  - O som está todo no arquivo, então o mashup toca igual sem a receita, como nos feitos antes dela, e sem as duas músicas no projeto.
  - Só o app escreve a receita. O comando `import_media` com `mashup` é recusado com `UnknownField`.
- O preparo continua se o projeto for salvo. Trocar de projeto ou fechar o app o interrompe, e nada dele fica no disco.
- Por baixo correm trabalhos comuns, `separate_stems` e `import_media`, que também aparecem em `jobChanged` e `listJobs`. Cancelar um deles para o mashup. Esses `separate_stems` são só do trecho, então o fim deles não quer dizer que a música inteira está separada.
- Depois de `cancelMashup`, outro `makeMashup` já é aceito. Se o anterior ainda estiver parando, o novo começa assim que ele parar.
- No chat, `suggest_mashups` devolve os pares e os motivos sem abrir a escolha nem iniciar o preparo. Só a pedido da pessoa, `make_mashup` e `cancel_mashup` iniciam ou interrompem o preparo quando o pedido é aplicado ([ADR 0012](../docs/adr/0012-pedido-da-ia-com-musica-tocando.md), decisão 9). Se a base vai mudar de lugar, a resposta de `make_mashup` traz `movesBase: true`, e a mudança entra no passo do pedido. Se faltar o modelo, a IA orienta a pessoa a usar a tela da Sala para autorizar o download.
- O progresso aparece na fila como no preparo pelo botão. No chat, `get_queue.mashup` também informa o desfecho do último preparo (`done`, `failed` ou `cancelled`) e a mensagem do aviso. Se a música pronta sair da fila, esse campo desaparece.

### Editor de transição

```json
{"id":"e1","songId":"s2","from":"Maré","orderWaits":true,
 "transition":{"type":"fade","beats":4,"seconds":3},
 "choices":{
   "cut":{"durations":[]},
   "fade":{"durations":[{"beats":2,"seconds":2},{"beats":4,"seconds":3}],"usual":4,"reason":"Já não dá tempo para uma troca mais longa."},
   "crossfade":{"durations":[],"blocked":"As velocidades são distantes, e as batidas brigariam."},
   "bassSwap":{"durations":[],"blocked":"As velocidades são distantes, e as batidas brigariam."}}}
```

- `id` é desta abertura do editor, e `applyTransition` o devolve. Se o editor já fechou, o pedido é recusado em vez de cair em outra dupla de músicas.
- `choices` traz sempre os quatro tipos e muda enquanto a música toca, porque o que cabe vai ficando mais curto. `usual` é a duração com que o tipo começa, `reason` explica o limite e `blocked` diz por que o tipo não pode ser usado.
- Devolva `beats` exatamente como veio. `seconds` já vem arredondado e é só para ler.
- O editor some sozinho quando as duas músicas deixam de ser vizinhas ou quando a troca entre elas começa.
- `orderWaits` é uma escolha deste computador, guardada nas preferências do app como o volume. Não muda o projeto nem o desfazer, e continua ao trocar de projeto. Começa ligado.
- As quatro ações são só da pessoa: a IA não tem ferramenta para elas.

### Volume do app

```json
{"op":"setOutputVolume","volumeDb":-18.06,"muted":false}
```

- É o quanto a pessoa ouve neste computador, guardado nas preferências do app. Não muda o projeto, a revisão nem o desfazer, e continua ao trocar de projeto. O volume da mixagem é outra coisa: `set_volume`.
- Os dois campos são obrigatórios. `volumeDb` vai de −120 (silêncio) a 0 dB. Fora disso, ou sem ser número, o pedido é recusado e nada muda. Com `muted`, `volumeDb` é o volume para onde voltar.
- A resposta traz `room`, com o novo `output`. Em um arraste, espere a resposta antes de enviar o próximo e pule os valores do meio.
- Fica fora de `RoomOperation`, de propósito: cada ação de lá vira uma ferramenta da IA, e o volume do computador é só da pessoa.
- Sem motor de som ou sem as preferências, a recusa é `Unavailable`, com a mensagem pronta para a pessoa.

### O que se ouve de cada música

`playback.sound` é da música que toca, e `mix.sound`, da que entra. As outras da fila não têm, então o estado não cresce com ela.

- **Ponto do arquivo:** na amostra `s` do projeto, soa a amostra `sourceOffsetSamples` + (`s` − `startSample`) × `speed` do arquivo original. É com ela que se pergunta a força de cada barra em [`readSpectrum`](#som-por-faixa-para-as-barras). Antes de `startSample` a música é silêncio. Use o de `sound`, e não `mix.startSample`: em uma subida (`fade`), a troca começa antes de a segunda música entrar.
- **`volume`:** pontos `[amostra do projeto, dB]` com tudo o que muda o volume da música junto: o volume da faixa, os fades do clipe e a curva. Entre dois pontos é uma reta em dB. Antes do primeiro e depois do último, vale o valor deles, e no fim da música ele é −120 dB, silêncio. Um fade é uma reta no ganho, e não em dB, então vira alguns pontos que ficam a até 0,5 dB dele.
- **`bass`:** só existe quando uma troca segura os graves da música. São pontos como os de `volume`, com o ganho do que está abaixo de `belowHz`. Com `g` sendo esse ganho e `w` a frequência dividida por `belowHz`, o som em uma frequência é multiplicado por √((g² + w¹⁶) ÷ (1 + w¹⁶)), a resposta do [EQ do motor](../audio/README.md).

Tudo sai do projeto, uma vez por mudança, e nada é medido enquanto a música toca. `session.room.bars` compara o que o estado diz com o som que sai do dispositivo. Se a forma do fade, da curva ou do EQ mudar no motor, esse teste falha.

### Salvar e trocar de projeto

`{"op":"saveProject"}` grava no lugar já escolhido e `{"op":"saveProjectAs"}` pergunta antes o nome e o lugar. Em um projeto que nunca foi salvo, os dois perguntam. O estado da Sala traz em `project` o que o cabeçalho mostra, e ele falta quando o app não sabe salvar:

```json
{"project":{"name":"Fim de tarde","unsaved":true,"saving":false}}
```

- `name` é o nome da pasta, e falta enquanto o projeto nunca foi salvo. `unsaved` diz que fechar agora perderia algo: é falso em um projeto que nunca foi salvo e não tem nenhuma música, mesmo que já tenha tido. `saving` dura até os arquivos estarem no disco.
- A resposta só vem no fim, com `room`, com `cancelled: true` se a pessoa desistiu ou com `SaveFailed`. A mensagem já vem pronta para ela ler, em português, e nada mudou. Copiar as músicas leva tempo, e a página pode pedir qualquer outra coisa enquanto espera. Só um segundo salvamento é recusado.
- Salvar não é edição: não muda a revisão do projeto nem entra no desfazer. O que muda durante o salvamento continua em `unsaved`.
- `copyProblem` só aparece enquanto a cópia automática falha. O texto já vem pronto para a pessoa ler, em português, e diz o que fazer. Ele chega sem a página pedir, na primeira falha, e as seguintes não mudam o estado. Sai sozinho quando uma cópia dá certo ou quando o projeto é salvo, então a página não oferece um botão para dispensar.
- `missing` traz os nomes das músicas cujo arquivo falta ou não abre, seja quando o projeto foi aberto ou depois com ele aberto, como `["Aurora","Maré alta"]`: o título ou, sem ele, o nome original do arquivo, sem a extensão. O projeto abre e continua normalmente, sem contar como alterado e sem perder a música, que fica em silêncio. Quando o arquivo volta e a música pode tocar de novo, ela sai da lista. `allMissing` só aparece, como `true`, quando faltam todas. Uma música que a pessoa já tirou da mixagem não entra na lista. `{"op":"dismissMissingSongs"}` tira o aviso e responde com `room`. Ele só volta se o projeto for aberto de novo ainda sem os arquivos, se outra música perder o arquivo, ou se a mesma voltar e sumir de novo.

`{"op":"newProject"}` põe um projeto vazio no lugar do aberto, e `{"op":"openProject"}` pergunta antes a pasta de um projeto salvo:

- **Nada para antes da hora.** O app lê e confere o outro projeto primeiro, pergunta sobre o que não foi salvo e só então baixa o som e troca. O projeto novo começa parado, no começo.
- **Resposta:** só vem no fim, com `room`, que já é o do projeto novo, com `cancelled: true` se a pessoa desistiu ou com `OpenFailed`. A mensagem já vem pronta para ela ler, em português. Nos dois últimos casos, o projeto aberto continua como se ninguém tivesse pedido.
- **Um de cada vez:** um segundo pedido, ou um pedido de salvar com a troca já começada, recebe `cancelled: true` na hora. Fechar o app toma o lugar de uma troca que ainda não começou.
- **O que era do anterior:** quem ainda esperava a escolha de músicas ou de um arquivo recebe `cancelled: true`, porque a escolha era para o outro projeto. Desfazer não volta a ele. Um `projectChanged` com o `projectId` novo avisa quem usa `subscribe`.

Antes de fechar ou de trocar de projeto com algo não salvo, o app pergunta. Enquanto espera, `project` traz também `"asking":true`, e a página mostra a pergunta. A resposta é `{"op":"answerSaveQuestion","answer":"save"}`, com `save`, `discard` ou `cancel`:

- **`save`** salva e segue, e responde como `saveProject`. Se algo mudar durante o salvamento, o app salva de novo antes de seguir. Se a pessoa desistir de escolher o lugar ou se salvar falhar, o projeto continua aberto.
- **`discard`** segue sem salvar, e **`cancel`** fica, com `cancelled: true` na resposta.
- A pergunta sai do estado assim que é respondida. Uma resposta atrasada, sem pergunta aberta, vale como `cancel`.

Se o projeto a abrir tem uma cópia automática mais nova que a versão salva, `openProject` espera a pessoa escolher, sempre depois da pergunta de salvar e com a música ainda tocando. Enquanto isso, `project` traz `offer`:

```json
{"offer":{"id":"…","kind":"version","name":"Praia","copiedAt":"2026-12-26T00:40:00Z","savedAt":"2026-12-24T22:05:00Z"}}
```

- `name` é o projeto que vai abrir. O `name` de fora ainda é o do aberto. As datas são em UTC, e a página as mostra no fuso da pessoa.
- A resposta é `{"op":"answerProjectOffer","id":"…","answer":"copy"}`, com `copy`, `saved` ou `cancel`. Ela volta na hora, com `room`, e a resposta do `openProject` diz como a abertura terminou. Com um `id` que já não vale, nada muda e volta `cancelled: true`, para um clique duplo não decidir sobre outro projeto.
- **`copy`** abre a cópia como alteração não salva. **`saved`** abre a versão salva, e a pergunta volta na próxima abertura até a pessoa salvar. Nenhum arquivo é apagado. A cópia já foi lida e conferida antes da pergunta, então ela abre mesmo que o arquivo suma até o clique.
- Se algo mudar no projeto aberto durante a escolha, a pergunta de salvar volta antes da troca. Fechar o app toma o lugar da escolha.
- Uma cópia estragada ou de outro projeto não é oferecida. A de uma mixagem que a pessoa não quis salvar também não, mas só depois que essa mixagem sai de fato: se ela cancelar a escolha, a cópia ainda vale.
- **Recuperar mixagem não salva (#236):** quando o app abre e encontra mixagens provisórias com músicas, `offer` chega com `kind: "recovery"`, `songCount` e `copiedAt` (UTC). `answerProjectOffer` aceita `recover`, `delete` ou `later` levando o `id` da oferta: `recover` carrega a mixagem (ou falha com `OpenFailed` e mantém os arquivos), `delete` remove a pasta e oferece a próxima perdida com um novo `id`, e `later` guarda tudo para a próxima abertura. `"Salvar a mixagem?"` (`asking`) tem precedência sobre `offer`.

Se a página não mostrar a pergunta, um segundo X abre a mesma pergunta em uma janela do sistema. Para saber se ela está na tela, o app procura `role="alertdialog"` na página.

Quem salva e troca é `ProjectControl` (`BridgeServices::project`). No app é o `ProjectSaver`, que também faz a cópia automática e decide quando perguntar (`leave`). Depois de uma troca, quem monta o projeto novo chama `projectReplaced`, para a ponte responder a quem ainda esperava.

Quem envia os eventos usa `encodeRoom` e `encodeRoomReading`, que devolve um texto vazio quando não há o que enviar. Com a página escondida não é preciso guardar nada: ao reaparecer, chame `encodeRoom` de novo e envie o estado daquele momento, que já traz o progresso.

## Chat com a IA

Como na Sala, o C++ manda o estado pronto para desenhar, e a página só mostra e pede. Quem o implementa é `chat::Control` ([core/ChatControl.h](../core/ChatControl.h)), em `BridgeServices::chat`. Sem ele, estes pedidos são recusados com `Unavailable`, e a tela não mostra chat nenhum. Se ele não abriu neste projeto, `readChat` funciona e traz `failed`, e as ações são recusadas com `Unavailable`.

```json
{"op":"chat","action":{"kind":"send","request":[{"kind":"text","text":"Troca "},{"kind":"song","id":"s4","name":"Pulso"},{"kind":"text","text":" por algo mais pesado"}]}}
```

| `action.kind` | O que faz | Campos |
| --- | --- | --- |
| `chooseAgent` | Escolhe quem recebe os pedidos e começa uma conversa nova | `agent`: `claude`, `codex` ou `openrouter`. A chave do OpenRouter fica fora do contrato. |
| `chooseModel` | Escolhe o modelo e o esforço de um agente, a partir do próximo pedido. Os dois vão juntos: o que falta volta ao padrão. A conversa continua, a não ser que o agente seja outro: aí também vale por `chooseAgent` | `agent`, `model` e `effort` |
| `checkAgents` | Confere de novo se os agentes estão instalados e conectados | |
| `setAskFirst` | Aprovar antes (`true`) ou aplicar direto (`false`), a partir do próximo pedido manual | `on` |
| `setAutoMode` | Ligar ou desligar o modo automático da Sala. Usa a cota da IA conectada e aplica as mudanças direto | `on` |
| `setLayout` | Guarda o lugar e o tamanho do chat neste computador | `layout`: `place` (`bottom` ou `side`) e, se a pessoa escolheu, `height` e `width` em pixels |
| `send` | Envia um pedido | `request`, em partes: texto, música (`id`) ou troca (`fromId` e `toId`). Os ids são de lugares na fila, e são eles que contam. `name` é só o que a pessoa viu |
| `sendAgain` | Repete um pedido em `conflict` ou `failed`, sobre o projeto de agora | `turnId` |
| `applyRest` | Aplica o que ainda pode mudar de um pedido em `conflict`, sem chamar a IA. Só quando `problem.actions` traz `applyRest`. Pode terminar em conflito de novo | `turnId` |
| `stop` | Para e descarta o que ainda não entrou no projeto | `turnId` |
| `accept` | Aplica a proposta. É recusado se ela já não for a atual | `proposalId` |
| `decline` | Descarta a proposta ou o pedido em conflito | `turnId` |
| `undo` | Desfaz todas as edições do pedido de uma vez | `turnId` |
| `newConversation` | Para o que estiver em andamento e esquece a conversa. O projeto continua como está | |

`readChat` devolve o estado em `chat`, e toda ação aceita também. Neste exemplo, um pedido terminou e outro espera a pessoa:

```json
{"revision":31,"agent":"claude","askFirst":true,"blocked":"Responda à proposta antes de pedir outra coisa.",
 "agents":[{"agent":"claude","ready":true},
   {"agent":"codex","ready":false,"problem":{"text":"O Codex não está instalado.","hint":"Instale o Codex e verifique de novo.","actions":["checkAgents"]}}],
 "warning":{"text":"O limite de uso do seu plano do Claude está perto do fim.","resetsAt":"2026-12-24T21:30:00Z"},
 "turns":[
   {"id":"t1","request":[{"kind":"text","text":"Sobe "},{"kind":"song","id":"s4","name":"Pulso"}],"state":"done","answer":"Feito.",
    "changes":[{"what":"Pulso","before":"3º lugar","after":"2º lugar"}],"heard":"Você vai ouvir na próxima troca.","undoBlocked":"Você mudou outra coisa depois."},
   {"id":"t2","request":[{"kind":"text","text":"Alonga "},{"kind":"transition","fromId":"s1","toId":"s2","name":"Maré → Lume"}],"state":"proposed","answer":"",
    "proposalId":"p1","question":"A troca já começou. Vale para a próxima?","changes":[{"what":"Passa para a próxima música"}]}]}
```

- **Agente:** com `ready: false` e sem `problem`, ainda está sendo conferido. `agent` falta até a pessoa escolher.
- **Modelo:** em cada agente, `models` traz o que o programa instalado oferece, `model` e `effort`, o que vale para o próximo pedido, e `modelProblem`, por que o modelo guardado não serve mais. Exemplo de um agente:

  ```json
  {"agent":"claude","ready":true,
   "models":[{"id":"opus","name":"Opus 5.6","efforts":["low","medium","high","xhigh","max"],"isDefault":true,"isOld":false},
     {"id":"sonnet","name":"Sonnet 5.6","efforts":["low","medium","high","xhigh","max"],"isDefault":false,"isOld":false},
     {"id":"claude-haiku-4-5-20251001","name":"Haiku 4.5","efforts":[],"isDefault":false,"isOld":true}],
   "model":{"id":"sonnet","name":"Sonnet 5.6"},"effort":"high"}
  ```

  - Sem `model`, vale o padrão do agente. Se a pessoa escolher a linha com `isDefault`, envie `chooseModel` sem `model`, para ela acompanhar o padrão quando ele mudar.
  - Sem `models`, o app ainda não tem a lista ou não conseguiu ler. Ofereça só “Padrão”. A conversa funciona, e o modelo já escolhido continua valendo.
  - Com `modelProblem`, nada é enviado a esse agente, e `blocked` diz por quê. O texto fica no campo.
  - Modelo recusado pela conta no meio de um pedido vira `failed`, com os botões `chooseModel` e `sendAgain`. O pedido continua ali.
- **Lugar do chat:** `layout` é o último guardado e serve só para a página que abre. Mudá-lo não muda a `revision` nem gera evento, porque quem o muda é a própria página. Fica nas preferências do app, como o volume. O que cabe na janela é a página que decide.
- **Chat que não abriu:** `failed` traz a frase pronta para mostrar no lugar do chat. O resto do estado deixa de valer. O próximo projeto tenta de novo, e `failed` some se der certo.
- O modo automático começa desligado, sem `autoMode`. Quando `autoMode.on` é verdadeiro, `waiting` explica uma espera que termina sozinha. Se não pôde ligar ou parou, `on` é falso e `problem` traz o motivo e as ações. Mesmo uma tentativa recusada pode mudar esse estado.
- `autoMode.mashups` mostra o plano de todos os lotes em ordem de preparo. Cada dupla traz os IDs das entradas (`voiceId`, `baseId`), os nomes (`voice`, `base`) e o estado (`status`). Faltam as que estão na fila (`queued`) ou em preparo (`preparing`). As demais ficaram prontas (`ready`), falharam (`failed`), foram canceladas (`cancelled`) ou perderam o encaixe na fila (`skipped`). Uma nova rodada pode substituir a previsão. Desligar o DJ limpa o plano.
- Uma rodada com `automatic: true` traz um rótulo em `request`. Quando é a última e está em `working`, o modo está trabalhando. As mudanças e o desfazer usam os mesmos campos e a mesma ação dos pedidos manuais.
- **Situação do pedido:** está em `state`, e cada valor é explicado em `ChatTurnState`. `proposed` também acontece sem “aprovar antes”, quando algo precisa ser confirmado, e `question` diz por quê.
- **Conflito:** um pedido em `conflict` não bloqueia o próximo. Se a pessoa enviar outro, ele é descartado junto e passa a `declined`. Já uma proposta aberta bloqueia, com o motivo em `blocked`.
- **Prazo para responder:** `timeLeft` traz os segundos que faltam, só em `proposed`. Quem implementa o chat conta o prazo e o envia de 1 a 120, sempre inteiro e arredondado para cima: com 0,2 s restantes, vai 1. O 0 é recusado pelo esquema, porque nesse ponto o pedido já é `expired`. A página só mostra o número: não conta nem decide que venceu.
- **Proposta expirada:** em `expired`, nada entrou e `changes` vem vazio. `movedOn` só existe nesse estado e diz se a música avançou durante a espera, para a página escolher a explicação.
- **Músicas que já começaram:** `started` só existe em `conflict` e lista, na ordem de mostrar, as músicas que o pedido não pode mais mudar. O `id` separa duas de mesmo nome. Se ainda dá para aplicar uma parte, `problem.actions` traz `applyRest`, e `changes` traz só essa parte. O resto em si fica no C++. Sem `started`, a causa foi outra, como uma mudança da pessoa.
- **O que mudou:** `changes` traz o que mudaria (`proposed`, `conflict`) ou o que mudou (`done`, `undone`). Nos outros estados, traz o que ficou apesar de parar, recusar ou falhar. Vazio, nada ficou.
- **Desfazer o pedido:** `undo` só vale enquanto o pedido for o último passo do projeto. Depois de qualquer outra edição, ele é recusado, e `undoBlocked` traz o motivo.
- **Problemas:** `text` e `hint` são os textos da ponte dos agentes, `actions`, os botões, e `code` (quando veio de um agente ou da ponte), o código de `bridge/errors.ts` para a tela escolher o passo certo sem adivinhar pelo texto. Um projeto trocado no meio do pedido é um `failed` sem `code`. Uma causa que esta versão do app não conhece também vem sem `code`: mostre só os textos.
- **Sistema:** `system` (`windows` ou `linux`) diz qual é o sistema deste computador para o guia mostrar o comando e o atalho do Terminal certos. Falta quando o hospedeiro não informou.
- **Hora do limite:** `resetsAt` vem em UTC, como a ponte informou, e a página mostra no fuso da pessoa. Falta quando o agente não disse. Ninguém inventa a hora.
- **Texto da IA:** é sempre texto, nunca HTML. Os textos do app já vêm em português.
- **Texto aos poucos:** enquanto a IA escreve, o evento `chatText` traz só o pedaço novo: `{"revision":32,"turnId":"t2","text":" Vou"}`. Ele só vale sobre a `revision` imediatamente anterior. Ignore um número menor ou igual ao que você tem e, se faltar algum no meio, peça `readChat`. Qualquer outra mudança chega inteira em `chatChanged`.
- **Página que recarregou ou estava escondida:** pede `readChat` e recebe tudo, com o texto até ali.
- **Quem envia os eventos** chama `encodeChat`, que escolhe entre os dois e não devolve nada quando nada mudou. Chame no máximo vinte vezes por segundo e só com a página visível. Ao reaparecer, uma chamada basta.
- **Recusas:** `error.message` já vem pronta para a pessoa ler, e nada mudou.
- **O que a página não vê:** quem implementa guarda o agente, o modelo e o esforço de cada um e “aprovar antes” para a próxima vez que o app abrir, mas não a conversa. Desfazer ou refazer pelo alto da tela também leva o pedido de `done` a `undone` e de volta.

## Seletor de arquivos

`{"op":"chooseMediaFile"}` abre o seletor nativo e só responde quando a pessoa escolhe ou desiste: com `path` (caminho absoluto em UTF-8, pronto para o trabalho `import_media`) ou com `cancelled: true`. Um segundo pedido com o seletor aberto, ou um app sem seletor, recebe `Unavailable`.

Por isso a ponte tem uma versão de `handleRequest` que responde por função de retorno. Ela responde na hora a todos os outros pedidos, menos aos que escolhem músicas para a [Sala](#sala) e aos que [salvam ou trocam o projeto](#salvar-e-trocar-de-projeto). O estado do seletor fica no `BridgeServices` da sessão. Se a sessão acabar com o seletor aberto, a resposta atrasada é descartada sem tocar no barramento.

## Como acrescentar um comando

1. Acrescente o comando tipado ao motor e defina o objeto em `$defs`, com `kind.const` igual a `commandName()`. Liste os campos obrigatórios, feche o objeto com `additionalProperties: false`, [descreva](#descrições) o comando e os campos e inclua a referência em `Command.oneOf`.
2. Faça a conversão em `CommandBridge.cpp` e acrescente um caso com valores distintos em `ContractTests.cpp`. Se usar uma palavra-chave nova, implemente-a em `Validation.cpp` e `generate.mjs` com testes.
3. Na raiz, rode `node contract/generate.mjs` e versione `ui/contract.generated.ts`. Para conferir sem alterar arquivos, rode `node contract/generate.mjs --check`. A CI e o CTest fazem essa conferência.
4. Acrescente o comando à sequência aleatória de `ChangeEventTests.cpp`, que falha enquanto ele não estiver lá. Ela prova que o evento conta tudo o que o comando muda. Se o comando criar uma lista ou um campo novo no projeto, leve-o também a `ProjectChanges`, a `core/ChangeNotes.cpp` e a `ui/projectChanges.ts`, que não compila enquanto o ignorar.
5. Se houver um código de erro novo, atualize o esquema, o mapeamento C++ e a mensagem em `ui/commands.ts`. Rode `build.cmd debug` e `build.cmd release`.
