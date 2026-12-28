# 0009. Como gravar e tocar a transição entre duas músicas

- Estado: Aceita
- Data: 2026-12-23

## Resumo

- A mixagem continua sendo um projeto comum, com uma faixa para cada música.
- Músicas de velocidade parecida tocam juntas na mesma velocidade, sem mudar o tom. Quando a próxima é distante demais, ela sobe na velocidade dela enquanto a atual some, no fim de um bloco (grupo de 8, 16 ou 32 batidas). As duas se cruzam por cerca de 2 segundos, com um grave só de cada vez.
- O projeto guarda a velocidade de cada música e o ponto exato em que ela entra. Por isso abre e toca igual, mesmo sem os arquivos temporários.
- Cada transição tem uma ficha com o tipo e a duração, para mudar depois à mão, por sugestão ou pelo chat.
- Trocar a próxima música não corta o som, enquanto a transição não começou.
- Desfazer sempre volta algo que a pessoa fez, nunca só o que o app montou sozinho. Com a música tocando, o que já tocou não muda.
- Sem batida confiável, a troca é curta e o app não tenta alinhar.

## O que o dono do projeto decidiu

Respostas de 2026-12-23: **A nas três perguntas, com uma mudança na primeira**. Entre um grupo e outro não há corte seco, e sim um fade de saída e um de entrada. As tabelas ficam como foram apresentadas, e o resto do documento já segue as respostas. Ele também aceitou o limite do desfazer com a música tocando (diferença 3, no fim).

No mesmo dia, depois da escuta 1, ele aprovou os limites de 6% e de 35 ms e trocou os dois fades pela **Subida** (nome provisório na tela), em que as músicas se cruzam em vez de tocar uma depois da outra. A receita está na parte 2.

**1. O que acontece com a velocidade ao longo da mixagem?** (decisão 13 de [engenharia.md](../engenharia.md))

| Opção | O que se ouve |
| --- | --- |
| **A. Grupos de músicas parecidas (recomendada)** | Dentro do grupo, todas tocam na velocidade da primeira, no máximo 6% mais rápidas ou lentas que o original. De um grupo para outro, corte seco. Uma lista muito variada tem mais cortes secos |
| B. Uma velocidade só para a mixagem toda | Nunca há mudança de velocidade, mas só cabem músicas parecidas. Levar uma de 90 para 128 BPM seria acelerar 42% |
| C. Cada música volta aos poucos à velocidade dela depois da transição | Músicas mais fiéis ao original e menos cortes secos. O esticador de hoje só faz velocidade constante, então ficaria para depois do MVP |

A opção A não impede a C no futuro.

**2. Qual é a transição padrão quando velocidade e tom combinam?** (decisão 2)

| Opção | O que se ouve |
| --- | --- |
| **A. Troca de graves em 16 batidas (recomendada)** | Cerca de 8 s a 120 BPM. A próxima entra sem grave e, no meio, os graves trocam de música |
| B. Troca de graves em 32 batidas | Cerca de 16 s, mais gradual. As vozes se misturam por mais tempo, e um erro de batida aparece mais |
| C. Crossfade em 16 batidas (uma abaixa enquanto a outra sobe) | Mais simples, mas os dois graves somam e o som pode embolar |

Nas três, se os tons não combinam, a transição cai para 8 batidas.

**3. Chegou a hora da transição e a próxima música ainda não está pronta. O que o app faz?** Uma música que o app já conhece fica pronta em cerca de 5 s. Uma que você acabou de adicionar ainda precisa ser lida e analisada, e leva de 20 a 25 s (música de 4 minutos).

| Opção | O que se ouve |
| --- | --- |
| **A. A atual toca mais um pouco (recomendada)** | A música que você escolheu entra na batida, uns 8 s depois do previsto, ou até uns 30 s se você acabou de adicioná-la. Se a atual acabar antes disso, entra outra que já esteja pronta |
| B. A escolhida entra na hora marcada | Corte seco, na velocidade original dela. Se ela acabou de ser adicionada, o app ainda não sabe onde está a batida, e a troca pode soar fora do ritmo |
| C. Entra a que já estava pronta | A transição sai perfeita, mas a sua escolha só toca depois |

## Contexto

O projeto tem um BPM só (`tempo.bpm`), e o motor toca todo clipe na velocidade original. Já existem o esticador (`stretchWav`, velocidade constante por arquivo), a grade de batidas com blocos, o volume fixo por faixa e as curvas de volume, que são salvas mas ainda não mudam o som. Falta decidir como juntar isso de forma que a mixagem possa ser salva, desfeita e mudada enquanto toca.

O [ADR 0004](0004-time-stretch-pre-renderizado.md) já decidiu que o esticamento é feito antes de tocar e que o arquivo esticado é cache. As provas citadas aqui usaram só áudio gerado por código e estão em [Provas](#provas).

## Decisão

### 1. Andamento por trechos
- `tempo` ganha o campo opcional `changes`, uma lista de `[batida, bpm]`. `tempo.bpm` vale do começo até a primeira marca. A mudança é em degrau e já vale na batida da marca: um clipe que começa exatamente nela está no andamento novo.
- A primeira música de um grupo toca na velocidade original e define o BPM dele. Assim o som começa sem esperar preparo. O BPM de um grupo que já começou não muda.
- A próxima entra no grupo se a velocidade dela ficar entre 0,94 e 1,06. Metade e dobro contam como iguais: 70 entra em um grupo de 140 com velocidade 1. Fora disso (90 e 128, por exemplo), começa outro grupo, com a Subida. A marca de andamento fica onde a próxima começa, então o resto da saída da atual já é contado no andamento novo. A montagem põe mais um ponto na marca, para a curva de saída não entortar ali.
- O limite conta sobre o original de cada música, e a próxima acompanha a atual na velocidade em que ela já está tocando. Em um grupo de 120, uma de 126 passa para uma de 114 sem trocar de grupo.
- A conversão de batida em tempo passa a ser uma função só, em `core/`. O motor já posiciona cada clipe em segundos e não depende do andamento do Tracktion.

### 2. Velocidade no clipe
- O clipe ganha o campo opcional `stretch`, com **`speed`: quantas vezes mais rápido que o original ele toca**. 0,963 é 3,7% mais lento. Sem o campo, vale 1. Fora de 2/3 a 3/2, o limite do esticador, o comando é recusado.
- `speed` só muda por um comando que peça isso. Mudar o BPM, ou criar e apagar uma marca, só move os clipes, como hoje (podem surgir espaços ou sobreposições). No Estúdio, quem quiser que as músicas acompanhem um BPM novo manda o BPM e as velocidades no mesmo grupo.
- **Dividir** copia `speed` para as duas partes. Elas tocam na mesma velocidade com uma marca no meio, e também se a marca for apagada depois.
- O BPM mostrado à pessoa vem da análise ou da correção à mão, não do clipe.
- `sourceOffsetSamples` e `lengthSamples` continuam em amostras do arquivo original. A duração na linha do tempo é `lengthSamples` ÷ `speed`.
- O nome do arquivo esticado vem do hash da mídia, da velocidade, da taxa e da versão do esticador. Ele nunca é regravado. Com velocidade 1, toca o próprio original.

O exemplo de `engenharia.md` guarda `originalBpm` e calcula a velocidade pelo andamento no início do clipe. Isso não se sustenta: 70 em um grupo de 140 daria 2, que é recusado, e a parte direita de um clipe dividido depois de uma marca mudaria de velocidade. Corrigir o campo ao dividir não basta, porque apagar a marca separaria as partes de novo. Nada foi salvo com ele ainda, então a troca não custa migração.

**Alinhamento.** A análise marca as batidas de 20 em 20 ms, e um baterista varia. Por isso o app não usa o BPM médio da música. Ele ajusta uma reta às batidas da transição em cada uma das duas músicas e tira daí a velocidade e o ponto de entrada, que pode cair em uma fração de batida. A próxima se alinha às batidas da atual como elas soam, e não à régua do projeto. O resultado fica gravado em `speed` e `startBeat`.

| Pior erro entre as batidas, 300 pares | BPM médio, 16 batidas | Reta, 16 batidas | Reta, 32 batidas |
| --- | --- | --- | --- |
| Música feita em computador | 20 ms | 15 ms | 14 ms |
| Baterista firme (varia 0,3%) | 76 ms | 20 ms | 28 ms |
| Baterista solto (varia 0,8%) | 160 ms | 29 ms | 45 ms |

Depois do ajuste, o app confere as batidas marcadas. Se alguma ficar a mais de 35 ms do par (limite aprovado na escuta 1), a transição é tratada como batida duvidosa.

**Subida.** É a passagem entre velocidades distantes. O dono do projeto a escolheu ouvindo dois pares, de 101 para 130 BPM e de 120 para 145, e depois aprovou os mesmos pares ao contrário, da mais rápida para a mais lenta:

- A atual some nas últimas 5 batidas do bloco.
- A próxima entra no começo de um bloco dela, em cima de uma batida da atual, 1 batida depois do começo da saída. Ela sobe por 6 batidas.
- As duas curvas de volume são seno ao quadrado, sem quina no começo nem no fim.
- A próxima sobe sem os graves (abaixo de uns 170 Hz). Eles entram ao longo de 1 batida da atual, em volta do ponto em que ela acaba.
  - **Nota do PR 8:** no EQ do motor o corte é 180 Hz, o que mais se aproxima do trecho aprovado. Com 170 Hz, um grave de 100 Hz só cairia 37 dB, contra 40 dB assim.
- As 6 batidas da subida contam na música mais rápida das duas, seja ela a atual ou a próxima. Contadas em uma próxima mais lenta, deixariam um buraco: de 140 para 80 BPM, o volume somado cairia 13,5 dB no meio da passagem, contra 7,7 dB assim.

A duração se escolhe pelas batidas da atual em que as duas soam juntas:

| Juntas | Saída | Entrada depois de | Subida | De 101 para 130 BPM | De 120 para 145 BPM | Ouvida? |
| --- | --- | --- | --- | --- | --- | --- |
| 2 | 3 | 1 | 3 | 2,0 s | 1,7 s | **Ainda não** |
| **4 (padrão)** | 5 | 1 | 6 | 3,4 s | 3,0 s | Sim |
| 8 | 10 | 2 | 12 | 6,7 s | 6,0 s | **Ainda não** |

Na curta, a saída leva 3 batidas, e não 2,5, para a próxima ainda entrar em cima de uma batida. Os graves levam sempre 1 batida.

### 3. A mixagem no projeto
- **Uma faixa por música.** Volume fixo, curva e efeitos já são da faixa, e `remove_track` tira tudo de uma vez.
- **O som vem só de clipes, fades e curvas.** O volume da transição usa os fades do clipe, que já tocam hoje e andam junto com ele. A Subida é a exceção: usa a curva de volume, porque o fade do clipe é uma reta. São 7 pontos por música, que ficam a até 0,5 dB da forma aprovada, metade do que se começa a notar. A troca de graves e os graves da Subida usam a curva do grave do EQ. No resto da música, a curva de volume fica livre para a pessoa.
- **Ficha da transição.** O projeto ganha a lista opcional `transitions`, com `id`, `type` (`cut`, `fade`, `crossfade` ou `bassSwap`), `fromClipId`, `toClipId` e `lengthBeats`. `lengthBeats` é quantas batidas da atual as duas músicas soam juntas. O `fade` é a Subida: aceita 2, 4 ou 8, e o resto da passagem sai desse número. O `cut` fica só para quem o escolher à mão. O motor ignora a ficha, então uma ficha errada nunca estraga o som. Apagar um dos clipes apaga a ficha no mesmo passo. Ao dividir, a ficha acompanha o fade: a da entrada fica na parte esquerda, que mantém o id, e a da saída passa para a direita. Se o corte cai dentro da transição, a ficha é apagada e sobram os clipes e fades.
- **Quem monta** é um módulo novo, `mix/`: recebe o retrato do projeto, as análises e o pedido, e devolve comandos comuns, enviados em um grupo. Pessoa, sugestão (F1-26), ordem automática (F1-19) e IA (F1-24, no rascunho dela) usam o mesmo caminho. A ferramenta `set_transition` do chat também chama `mix/`. O comando que só grava a ficha tem outro nome, `set_transition_info`, e não vira ferramenta, para o chat não dizer que alongou uma virada que soa igual.
  - **Nota do PR 6:** `mix/` devolve como as duas músicas devem ficar, e não comandos, porque a Sala compara antes e depois e envia só a diferença ([ADR 0010](0010-fila-da-sala.md)).
- **Mudar a duração** primeiro prolonga a saída da música atual, o que não desloca nada. Só adianta a próxima, e tudo depois dela, se a atual não tiver mais blocos.
- **Adiar ou adiantar uma música** desloca, sem gerar de novo, tudo o que vem depois: clipes, marcas e pontos das curvas das faixas e do master. Ao adiar, a curva da música atual segura no bloco a mais o valor que tinha no começo da transição, e nada antes dali muda. Ao adiantar, os pontos do pedaço que deixa de tocar saem junto. O app só adianta a pedido da pessoa, e avisa antes se houver ali um ajuste feito à mão.
- **Mudar o tipo ou a duração** gera fades e curva de novo. `mix/` compara os atuais com o que teria gerado e avisa antes de trocar um ajuste feito à mão. Desfazer o traz de volta.
- **Não há objeto “sequência”.** A ordem é a posição dos clipes. O app monta até 10 músicas à frente (sugestão). As outras esperam na fila, cujo formato é da F1-19.

### 4. Se a análise mudar
Uma mixagem salva não muda sozinha, porque tudo o que ela usa para tocar está no projeto. Análise nova ou correção à mão só vale para a próxima montagem. Sem o cache da análise, a mixagem toca, e só mudar uma transição espera a música ser analisada de novo.

- **Nota de 25/12/2026 (#70):** a Sala também não refaz a mixagem reaberta quando as análises terminam. As trocas ficam como foram salvas, também as de “Próxima” e os cortes, e o projeto não aparece como alterado. Ela só monta de novo a partir do ponto em que a fila muda ou em que a pessoa pede outra troca. A exceção é a próxima música cujo arquivo na outra velocidade não ficou pronto a tempo: ela entra sem ele, para não haver silêncio.
  - **Precisão de 27/12/2026 (#320):** nesse caso, a próxima entra no mesmo ponto em que a troca salva começava, na velocidade original e com a troca curta de 3 segundos. Um corte continua corte. Se a pessoa voltar para antes desse ponto e o arquivo já estiver pronto, a mixagem volta a ser a que foi salva.

### 5. Mudar enquanto toca
- **Preparo:** as duas próximas músicas são esticadas antes. Uma troca passa a nova para a frente.
- **Até quando:** até 2 s antes de a transição começar (sugestão; a troca mais lenta medida levou 0,8 s). Depois disso ela termina como está, e a mudança vale para a seguinte. Desfazer e refazer têm o mesmo limite.
- **Trocar a pedido, em “Próxima” ou em uma música da fila.** O dono do projeto decidiu em 2026-12-24 que um clique corta para a música na hora e dois cliques fazem uma transição.
- **Dois cliques: a troca começa no próximo compasso.** A espera curta vale mais que a frase inteira, então a música atual pode sair no meio de uma. A troca automática, no fim da música, continua no início de um bloco.
  - A troca é do tipo de sempre, só que mais curta: 8 batidas juntas, ou a Subida de 4. No pior caso, ela começa 4,7 s depois do clique a 90 BPM, 3,9 s a 124 e 3,4 s a 174, já com os 2 s acima. Se não há um compasso firme logo adiante, entra a troca de 3 s, sem alinhar e sem esperar.
  - **Metade de cada música.** Uma troca dura no máximo metade do que cada música toca. Na troca a pedido isso vale só para a que entra, porque a que sai pode ter tocado pouco. Em troca, ela termina de entrar antes de sair.
  - **Velocidade.** A próxima mantém a velocidade do arquivo que já está pronto, se as batidas ficarem a até 35 ms. Em pares simulados, medir de novo em cada ponto de saída daria de 5 a 19 velocidades por par, e cada arquivo novo leva alguns segundos.
- **Um clique: corte seco.** O limite de 2 s não vale aqui, porque a reprodução salta em vez de esperar.
  - A música escolhida entra no projeto 0,4 s à frente do que toca, tempo para a edição ficar pronta sem mexer no que se ouve. Em seguida a reprodução salta para lá. O motor abre o arquivo e monta o grafo antes do salto, então ela soa em menos de 0,1 s.
  - Ela começa no primeiro som do arquivo (acima de −60 dBFS), medido na importação, e na velocidade original. Esse ponto só fica na memória: em um projeto reaberto, ela começa no início do arquivo.
  - A que sai cai em 5 ms no projeto e em 4 ms no salto. O projeto guarda até 0,5 s dela que ninguém ouviu.
  - As trocas seguintes são montadas de novo a partir dela, no ritmo.
- **O que já tocou não muda.** A regra é da Sala (`mix/`), não do barramento, porque no Estúdio a pessoa edita qualquer ponto.
- **Se a próxima não está pronta**, porque falta ler, analisar ou esticar, o app adia a entrada, um bloco por vez, enquanto a atual tiver blocos (pergunta 3). Depois valem as três saídas de `engenharia.md`: outra música pronta, a próxima na velocidade original com fade, ou uma saída suave com aviso.
  - **Nota de 25/12/2026 (#71):** a troca automática já sai no último bloco, então não há bloco para adiar. As saídas são quatro e estão em “Quando a próxima não está pronta”, em [engenharia.md](../engenharia.md).
- **Arquivos abertos:** o motor só solta um arquivo com o som parado. Hoje, tirar da lista uma mídia em uso interrompe a música atual: de 9 a 15 ms em 11 de 12 vezes, e 164 ms em uma.
  - **Nota do PR 4:** o motor agora também solta arquivos com o som tocando, alguns segundos depois de a música sair do projeto. Tirar da lista uma mídia que não está soando não interrompe mais a atual. A música que já tocou continua no projeto e segura o arquivo dela.

**Desfazer e o que o app monta sozinho.** Montar mais uma música, adiar a entrada ou usar outra que está pronta vira um passo próprio, marcado como automático no barramento.

- **Desfazer** leva os passos automáticos do topo junto com o último passo da pessoa. **Refazer** traz o passo da pessoa e os automáticos que vinham logo depois dele.
- **Só há passos automáticos**, como em um projeto recém-aberto ou recuperado: não há o que desfazer.
- **O app monta algo logo depois de um desfazer:** o refazer continua valendo. O barramento guarda um histórico do JUCE para cada passo, em uma lista de feitos e outra de desfeitos, e a montagem não mexe na segunda. Com um histórico só, `undoCurrentTransactionOnly()` devolveria o refazer, mas apagaria a montagem, e a recusa da Sala não teria como trazê-la de volta. Uma edição da pessoa descarta o refazer, como hoje.
- **Um adiamento já tocou, e a pessoa desfaz uma edição de mais adiante:** `mix/` compara o projeto antes e depois, até o limite de 2 s, e refaz por cima o que o app fez e já tocou, no mesmo desfazer. O motor só recebe o resultado final.
- **A própria edição da pessoa já tocou:** a Sala recusa, explica o motivo e nada muda. Com a música parada, tudo pode ser desfeito.

### 6. Batida pouco confiável

| Situação | Transição |
| --- | --- |
| `Steady`, ou `LongGap` com um bloco inteiro na saída de uma e na entrada da outra | A padrão, se passar na conferência de 35 ms |
| Batida boa, velocidades a mais de 6% | Subida no fim de um bloco, com marca de andamento |
| `NoClearBeat`, `TempoChanges`, compasso que não é de 4 ou reprovada na conferência | Crossfade de 3 s (sugestão), sem alinhar |

Na troca curta, a música sem batida confiável toca na velocidade original. O andamento do projeto só muda na próxima música com batida confiável.

### 7. Salvar, reabrir e recuperar
- Tudo está no `projeto.json`, em campos opcionais, com `formatVersion` 1. O autosave grava o mesmo conteúdo. Como cada montagem é um grupo atômico, ele nunca pega uma pela metade.
- Ao abrir, o app refaz os arquivos esticados que faltam, começando pelos primeiros. Enquanto o arquivo não fica pronto, o clipe fica em silêncio, como uma mídia que falta, e a tela avisa. O mesmo vale para quem muda a velocidade de uma música no Estúdio.
- O projeto salvo inclui o que já tocou e o que estava montado. A posição de reprodução não é salva: depois de uma queda, a mixagem abre parada no começo, sem as edições feitas depois do último autosave (até 2 minutos).

## Exemplo

Duas músicas, de 124 e 128,7 BPM, a 48 kHz. Ids encurtados, e campos no valor padrão omitidos.

```json
{
  "formatVersion": 1,
  "tempo": { "bpm": 124.0, "timeSignature": [4, 4] },
  "tracks": [
    { "id": "ta", "name": "Música A",
      "effects": [{ "id": "ea", "type": "eq3", "params": { "lowFreqHz": 180 } }],
      "clips": [{ "id": "ca", "mediaId": "ma", "startBeat": 3.0,
        "sourceOffsetSamples": 0, "lengthSamples": 8570323, "fadeOutBeats": 8 }],
      "automation": [{ "param": "ea.lowGainDb", "points": [[363.5, 0], [364.5, -48]] }] },
    { "id": "tb", "name": "Música B",
      "effects": [{ "id": "eb", "type": "eq3", "params": { "lowFreqHz": 180 } }],
      "clips": [{ "id": "cb", "mediaId": "mb", "startBeat": 356.0,
        "sourceOffsetSamples": 31200, "lengthSamples": 10048800, "fadeInBeats": 8,
        "stretch": { "speed": 0.963480963 } }],
      "automation": [{ "param": "eb.lowGainDb", "points": [[363.5, -48], [364.5, 0]] }] }
  ],
  "transitions": [
    { "id": "x1", "type": "bassSwap", "fromClipId": "ca", "toClipId": "cb", "lengthBeats": 16 }
  ]
}
```

B toca a 124 ÷ 128,7 = 0,963 da velocidade original. A transição vai da batida 356 à 372, e os graves trocam na 364. Das curvas do grave, o exemplo só mostra as pontas: entre elas há mais 5 pontos, na forma da Subida. Uma terceira música, de 90 BPM, entraria com a Subida, 4 batidas antes do fim de um bloco de B, e `"changes": [[800, 90]]` em `tempo`.

A montagem envia um grupo, “Emendar Música A e Música B”, nesta ordem:

1. `set_project_tempo` (124)
2. `add_track` e `create_clip` de cada música, já com `stretch` e fades
3. `add_effect` (`eq3`) nas duas faixas
4. `add_automation_points` para o grave de cada faixa
5. `set_transition_info` (**novo**), que cria ou muda a ficha

Também são novos `set_clip_speed`, `remove_transition_info`, `set_tempo_change` e `remove_tempo_change`. O nome do parâmetro do EQ segue `engenharia.md` e é confirmado na F1-8.

## Alternativas

- **Um BPM só, ou cada música no BPM dela:** são as opções B e C da pergunta 1.
- **Sem marcas, com o BPM só como régua:** a velocidade no clipe permitiria isso, mas a partir do segundo grupo as batidas do projeto não seriam as da música, e “16 batidas” na ficha não seriam 16 batidas ouvidas.
- **Mapa de todas as batidas no clipe:** acompanharia um baterista solto, mas também pede velocidade variável. Pode entrar depois, como campo opcional de `stretch`.
- **Só clipes e curvas, sem ficha:** mudar a duração exigiria adivinhar o que é transição, e o chat não teria o que citar.
- **Transição calculada pelo motor na hora de tocar:** criaria duas fontes para o mesmo som, e a pessoa não poderia ajustar o resultado.
- **Duas faixas alternadas, como dois decks:** visual mais compacto, mas o volume fixo e o EQ são da faixa, e inserir uma música trocaria todas as seguintes de lado.
- **Montar só a próxima:** as transições seguintes não existiriam ainda, e a pessoa não poderia ajustá-las antes.
- **Montar a fila inteira:** com 202 faixas, cada troca levou de 120 a 170 ms no motor, contra 30 a 53 ms com 42.
- **Montagem automática fora do desfazer:** o histórico do JUCE guarda posições em listas, e mudar o projeto por fora estragaria os passos antigos.
- **Montagem automática dentro do último passo da pessoa:** é impossível logo depois de um desfazer ou em um projeto recém-aberto, e um adiamento que tocou prenderia uma edição que ainda não tocou.

## Consequências

- O fade é uma reta, então o meio de um crossfade pode soar cerca de 3 dB mais baixo. Se incomodar, a F1-18 passa a usar a curva de volume.
- Na Subida padrão, o volume somado cai cerca de 6 dB no meio da passagem nos pares aprovados, e até 7,7 dB quando a próxima é mais lenta. É conta sobre as curvas, sem contar os graves presos.
- O volume da Subida fica na faixa, e não no clipe. No Estúdio, mover o clipe precisa levar os pontos junto, como na troca de graves.
- Uma música feita em computador ainda pode ficar até 15 ms fora, por causa das marcas de 20 ms. Se a batida soar dupla, o próximo passo é refinar o ponto pelo próprio áudio. **Nota da #504:** feito. A análise agora leva cada marca para onde o som da batida começa. O passo de 20 ms só sobra onde não há um ataque claro.
- O cache pesa mais que o previsto no ADR 0004: 92 MB por música de 4 minutos, porque o arquivo é estéreo de 32 bits. Como o motor só solta os arquivos com o som parado, uma noite de música acumula cerca de 1,4 GB por hora. O limite precisa contar com isso. **Nota do PR 4:** a conta continua valendo por outro motivo. O motor já solta arquivos com o som tocando, mas as músicas que já tocaram seguem no projeto. As que foram trocadas antes de tocar não se acumulam mais.
- Uma versão do app sem estes campos recusa o projeto novo, como já acontece com as curvas.

### Diferenças em relação a `engenharia.md`

O PR 2 atualiza o documento nestes pontos:

1. **Clipe esticado:** o documento usa `lengthBeats` e `originalBpm`. Aqui ficam `lengthSamples`, que o esquema já exige em todo clipe, e `speed`.
2. **RF-13:** diz que as transições usam volume e EQ automatizados. Aqui o volume usa fades, e a curva fica para o EQ e para a Subida.
3. **RF-07:** promete desfazer e refazer ilimitados. Com a música tocando, fica de fora a edição que já tocou ou que toca em menos de 2 s. Como o histórico é linear, ela também segura as edições mais antigas. Parar a música libera todas.
4. **Próxima que não está pronta:** entra a opção de adiar antes das três saídas do documento, que são sugestão.
5. **Transição padrão:** a decisão 2 estava em aberto. Fica a troca de graves em 16 batidas.
6. **Ferramentas do chat:** `set_transition` e `sync_clip_to_tempo` continuam na lista, mas calculam e enviam um grupo de comandos, em vez de serem um comando cada.
7. **Velocidades distantes:** o documento manda fazer um corte seco entre grupos. Aqui é a Subida.

## Divisão em pull requests

| PR | Entrega | Depende de | Linhas (estimativa, com testes) |
| --- | --- | --- | --- |
| 1 | `mix/` começa pelas contas: escolher os blocos, alinhar e conferir os 35 ms (#164). Um programa de escuta, fora da `main`, junta duas músicas do PC em um WAV | – | 600 |
| – | **Escuta 1, feita em 2026-12-23:** o dono do projeto ouviu pares de músicas dele. Aprovou os que tocam juntos e escolheu a Subida para os distantes | 1 | – |
| 1B | Subida em `mix/`: tempos, durações e pontos da curva de volume | Escuta 1 | 400 |
| 2 | `stretch` no clipe e na divisão: modelo, comandos, contrato, salvamento | Escuta 1 | 600 |
| 3 | Passo automático no histórico, e desfazer e refazer da tela passando pela Sala (`core/` e `contract/`) | – | 500 |
| 4 | Motor toca o arquivo esticado no lugar certo e não corta o som ao trocar | 2 | 500 |
| 5 | Esticar em segundo plano, com cache limitado (parte 2 da F1-17, #69) | 2 | 800 |
| 6 | `mix/` monta crossfade, Subida e corte seco no projeto, com a ficha, o tipo, a duração e o deslocamento do que vem depois. A Subida ainda não segura os graves | 1B e 2 | 700 |
| 7 | Marcas de andamento e Subida entre velocidades, com salvar, reabrir sem cache e recuperar | 4, 5 e 6 | 700 |
| 8 | Troca de graves, e os graves presos na Subida | 7 e a curva de EQ (F1-8, parte 2) | 300 |
| 9 | Trocar a próxima, desfazer e refazer enquanto toca, com adiamento | 3 e 7 | 700 |
| 10 | Ligação na tela provisória, com tipo e duração | 8, 9, análise no app (F1-16, 3B) e limitador (#152) | 500 |
| – | **Escuta 2: no app, trocando a próxima com a música tocando** | 10 | – |

- **O programa de escuta não entra na `main`**, porque sairia no PR 6. Ele fica no branch `feat/f1-18-programa-de-escuta`, registra o arquivo esticado como uma mídia comum e renderiza com o motor de hoje. Só as contas de `mix/` e os testes delas ficam.
- **Enquanto não houver curva de EQ**, a Subida usa as mesmas curvas de volume, sem segurar os graves.
- **O PR 8 veio antes do 7 e do resto do 6** (tipo, duração e deslocamento), para a primeira versão do app já soar com um grave só de cada vez. Ele não depende das marcas de andamento.
- **Nota de 25/12/2026 (#70):** o dono do projeto passou as marcas de andamento (`tempo.changes`, do PR 7) para a fase 3A. Só a grade e o BPM do projeto, no Estúdio, precisam delas: na Sala, cada clipe já guarda a própria velocidade e o ponto de entrada. O resto do PR 7 fica na fase 1: a Subida entre velocidades, salvar, reabrir sem cache e recuperar.
- **Em paralelo:** 1 e 3 (o 3 só depois do aceite), e mais tarde 4, 5 e 6. O 2 e o 3 mexem nos mesmos arquivos de `core/` e `contract/`, então não andam juntos.
- **Necessário para o MVP:** todos. Se o prazo apertar, o primeiro a esperar é o 8, com crossfade no lugar da troca de graves e a Subida sem segurar os graves. Como o RF-20 a pede na fase 1, essa escolha cabe ao dono do projeto.
- **Pode ficar para depois, sem mudar o formato salvo:** avisar sobre ajustes feitos à mão, que só o Estúdio (3A) permite; oferecer “refazer esta transição” quando a análise mudar; escolher um BPM no meio do grupo para caber mais músicas (F1-19); levar as músicas junto quando a pessoa muda o BPM (3A).

## Provas

Programas descartáveis, fora do repositório, em Release no Windows, com o código da `main`.

- **Alinhamento:** 300 pares por caso, de 100 a 140 BPM, com batidas arredondadas para 20 ms e grade `Steady` pelo `buildBeatGrid` real. A simulação supõe que a análise só erra no arredondamento.
- **Esticador:** três pares passaram por `stretchWav`. O erro medido no áudio ficou a até 0,25 ms do calculado. Apagar e refazer deu arquivos idênticos, byte a byte.
- **Histórico:** cópia de `core/` com o passo automático, sobre o JUCE da versão fixada. Em 400 sequências aleatórias (14 mil edições, com a música parada e andando), cada desfazer voltou exatamente uma edição da pessoa e nada antes do limite mudou. Parada, a pessoa chegou a todas as edições, mesmo com o app montando a cada passo. Em 409 vezes foi preciso repor um adiamento que já tinha tocado. Três versões quebradas de propósito falharam no teste.
- **Caminho do PR 1:** duas músicas de cliques, de 124 e 128,7 BPM, emendadas com um crossfade de 16 batidas só com os comandos de hoje. No som renderizado, o pior par de batidas ficou a 4,8 ms, o mesmo que as marcas de 20 ms já previam.
- **Motor:** com a música atual tocando em uma saída simulada, 12 trocas da próxima por um arquivo novo e 12 voltas, conferidas amostra por amostra. Com a mídia mantida na lista, a atual saiu inteira com 2, 42 e 202 faixas. A nova só perdeu o começo quando a troca veio 200 ms antes ou menos. Com quatro simulações ao mesmo tempo, a troca levou até 0,3 s com 42 faixas e 0,8 s com 202, e a pausa ao tirar a mídia da lista chegou a 260 ms.

**Não verificado:** música de verdade fora dos pares da escuta 1, Linux, placa de som, faixas com EQ e arquivos longos no teste do motor, desfazer depois que o app usou outra música no lugar da escolhida, e se soam bem o crossfade de 3 s, a troca de graves em 16 batidas, a Subida curta e a longa.
