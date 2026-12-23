# 0009. Como gravar e tocar a transição entre duas músicas

- Estado: Proposta
- Data: 2026-12-23

## Resumo

- A mixagem continua sendo um projeto comum, com uma faixa para cada música.
- Músicas de velocidade parecida tocam juntas na mesma velocidade, sem mudar o tom. Quando a próxima é distante demais, o app corta seco no começo de um bloco (grupo de 8, 16 ou 32 batidas) e segue na velocidade dela.
- O projeto guarda a velocidade de cada música e o ponto exato em que ela entra. Por isso abre e toca igual, mesmo sem os arquivos temporários.
- Cada transição tem uma ficha com o tipo e a duração, para mudar depois à mão, por sugestão ou pelo chat.
- Trocar a próxima música não corta o som, enquanto a transição não começou.
- Sem batida confiável, a troca é curta e o app não tenta alinhar.

## O que o dono do projeto decide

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

**3. Você troca a próxima música em cima da hora, e ela ainda não está pronta. O que o app faz?** Preparar uma música de 4 minutos leva cerca de 5 s.

| Opção | O que se ouve |
| --- | --- |
| **A. A atual toca mais um bloco (recomendada)** | A música que você escolheu entra na batida, uns 8 s depois do previsto. Se a atual estiver acabando, vale a opção B |
| B. A escolhida entra na hora marcada | Corte seco, na velocidade original dela |
| C. Entra a que já estava pronta | A transição sai perfeita, mas a sua escolha só toca depois |

## Contexto

O projeto tem um BPM só (`tempo.bpm`), e o motor toca todo clipe na velocidade original. Já existem o esticador (`stretchWav`, velocidade constante por arquivo), a grade de batidas com blocos, o volume fixo por faixa e as curvas de volume, que são salvas mas ainda não mudam o som. Falta decidir como juntar isso de forma que a mixagem possa ser salva, desfeita e mudada enquanto toca.

O [ADR 0004](0004-time-stretch-pre-renderizado.md) já decidiu que o esticamento é feito antes de tocar e que o arquivo esticado é cache. As provas citadas aqui usaram só áudio gerado por código e estão em [Provas](#provas).

## Decisão

### 1. Andamento por trechos
- `tempo` ganha o campo opcional `changes`, uma lista de `[batida, bpm]`. `tempo.bpm` vale do começo até a primeira marca. A mudança é em degrau.
- A primeira música de um grupo toca na velocidade original e define o BPM dele. Assim o som começa sem esperar preparo. O BPM de um grupo que já começou não muda.
- A próxima entra no grupo se a velocidade dela ficar entre 0,94 e 1,06. Metade e dobro contam como iguais: 70 entra em um grupo de 140. Fora disso (90 e 128, por exemplo), começa outro grupo, com uma marca e corte seco.
- A F1-19 pode escolher um BPM no meio do grupo para caber mais músicas. O formato já permite.
- A conversão de batida em tempo passa a ser uma função só, em `core/`. O motor já posiciona cada clipe em segundos e não depende do andamento do Tracktion.

### 2. Velocidade no clipe
- O clipe ganha o campo opcional `stretch`, com `mode` e `originalBpm`, como o exemplo de `engenharia.md` já previa. **Velocidade = BPM do projeto no início do clipe ÷ `originalBpm`**, constante no clipe inteiro. Fora de 2/3 a 3/2, o comando é recusado.
- `sourceOffsetSamples` e `lengthSamples` continuam em amostras do arquivo original. A duração na linha do tempo é `lengthSamples` ÷ velocidade.
- Dividir um clipe mantém a velocidade nas duas partes, mesmo com uma marca de andamento no meio.
- O nome do arquivo esticado vem do hash da mídia, da velocidade, da taxa e da versão do esticador. Ele nunca é regravado. Com velocidade 1, toca o próprio original.

**Alinhamento.** A análise marca as batidas de 20 em 20 ms, e um baterista varia. Por isso o app não usa o BPM médio da música. Ele ajusta uma reta às batidas da transição em cada uma das duas músicas e tira daí a velocidade e o ponto de entrada, que pode cair em uma fração de batida. A próxima se alinha às batidas da atual como elas soam, e não à régua do projeto. O resultado fica gravado em `originalBpm` e `startBeat`.

| Pior erro entre as batidas, 300 pares | BPM médio, 16 batidas | Reta, 16 batidas | Reta, 32 batidas |
| --- | --- | --- | --- |
| Música feita em computador | 20 ms | 15 ms | 14 ms |
| Baterista firme (varia 0,3%) | 76 ms | 20 ms | 28 ms |
| Baterista solto (varia 0,8%) | 160 ms | 29 ms | 45 ms |

Depois do ajuste, o app confere as batidas marcadas. Se alguma ficar a mais de 35 ms do par (sugestão, a ajustar ouvindo), a transição é tratada como batida duvidosa.

### 3. A mixagem no projeto
- **Uma faixa por música.** Volume fixo, curva e efeitos já são da faixa, e `remove_track` tira tudo de uma vez.
- **O som vem só de clipes, fades e curvas.** O volume da transição usa os fades do clipe, que já tocam hoje e andam junto com ele. A troca de graves usa a curva do grave do EQ. A curva de volume fica livre para a pessoa.
- **Ficha da transição.** O projeto ganha a lista opcional `transitions`, com `id`, `type` (`cut`, `crossfade` ou `bassSwap`), `fromClipId`, `toClipId` e `lengthBeats`. O motor a ignora, então uma ficha errada nunca estraga o som. Apagar um dos clipes apaga a ficha no mesmo passo.
- **Quem monta** é um módulo novo, `mix/`: recebe o retrato do projeto, as análises e o pedido, e devolve comandos comuns, enviados em um grupo. Pessoa, sugestão (F1-26), ordem automática (F1-19) e IA (F1-24, no rascunho dela) usam o mesmo caminho, e cada mudança é um passo de desfazer.
- **Mudar a duração** primeiro prolonga a saída da música atual, o que não desloca nada. Só adianta a próxima, e tudo depois dela, se a atual não tiver mais blocos.
- **Ajuste feito à mão por cima.** Fades e curva dependem só do tipo, da duração e da posição, então `mix/` sabe o que teria gerado e compara. Se está diferente, avisa que mudar o tipo ou a duração vai trocar os ajustes daquela transição. Desfazer os traz de volta.
- **Não há objeto “sequência”.** A ordem é a posição dos clipes. O app monta até 10 músicas à frente (sugestão). As outras esperam na fila, cujo formato é da F1-19.

### 4. Se a análise mudar
Uma mixagem salva não muda sozinha, porque tudo o que ela usa para tocar está no projeto. Análise nova ou correção à mão só vale para a próxima montagem. O app pode oferecer “refazer esta transição”, que é uma edição comum. Sem o cache da análise, a mixagem toca. Só mudar uma transição espera a música ser analisada de novo.

### 5. Mudar enquanto toca
- **Preparo:** as duas próximas músicas são esticadas antes. Uma troca passa a nova para a frente.
- **Até quando:** até 2 s antes de a transição começar (sugestão; a troca mais lenta medida levou 0,8 s). Depois disso ela termina como está, e a mudança vale para a seguinte.
- **O que já tocou não muda.** Essa regra é da Sala (`mix/`), não do barramento, porque no Estúdio a pessoa edita qualquer ponto. O limite vem da posição de reprodução e fica só na memória.
- **Desfazer e refazer:** cada passo guarda a primeira batida cujo som ele altera. Com a música tocando, a Sala recusa desfazer ou refazer um passo que mexe no que já tocou e explica o motivo. Com a música parada, tudo pode ser desfeito.
- **Montagem automática:** montar mais uma música ou adiar a entrada entra no último passo, sem criar outro. Assim, desfazer sempre volta algo que a pessoa fez.
- **Se o esticamento não terminou:** o app adia a entrada, um bloco por vez, enquanto a atual tiver blocos (pergunta 3). Depois valem as três saídas de `engenharia.md`: outra música pronta, a próxima na velocidade original com corte seco, ou uma saída suave com aviso.
- **Arquivos abertos:** o motor só solta um arquivo de música com o som parado. Hoje, tirar da lista uma mídia em uso faz o motor parar e retomar, e a música atual some por um instante: de 9 a 15 ms em 11 de 12 vezes, e 164 ms em uma.

### 6. Batida pouco confiável

| Situação | Transição |
| --- | --- |
| `Steady`, ou `LongGap` com um bloco inteiro na saída de uma e na entrada da outra | A padrão, se passar na conferência de 35 ms |
| Batida boa, velocidades a mais de 6% | Corte seco no começo de um bloco, com marca de andamento |
| `NoClearBeat`, `TempoChanges`, compasso que não é de 4 ou reprovada na conferência | Crossfade de 3 s (sugestão), sem alinhar |

Na troca curta, a música sem batida confiável fica sem `stretch` e toca na velocidade original. O andamento do projeto só muda na próxima música com batida confiável.

### 7. Salvar, reabrir e recuperar
- Tudo está no `projeto.json`, em campos opcionais, com `formatVersion` 1. O autosave grava o mesmo conteúdo. Como cada montagem é um grupo atômico, ele nunca pega uma pela metade.
- Ao abrir, o app refaz os arquivos esticados que faltam, começando pelos primeiros. A primeira música do grupo não precisa de preparo. Enquanto o arquivo não fica pronto, o clipe fica em silêncio, como uma mídia que falta, e a tela avisa. O mesmo vale para quem muda o BPM no Estúdio.
- O projeto salvo inclui o que já tocou e o que estava montado. A posição de reprodução não é salva: depois de uma queda, a mixagem abre parada no começo, sem as edições feitas depois do último autosave (até 2 minutos).

## Exemplo

Duas músicas, de 124 e 128,7 BPM, a 48 kHz. Ids encurtados, e campos no valor padrão omitidos.

```json
{
  "formatVersion": 1,
  "tempo": { "bpm": 124.0, "timeSignature": [4, 4] },
  "tracks": [
    { "id": "ta", "name": "Música A",
      "effects": [{ "id": "ea", "type": "eq3", "params": { "lowGainDb": 0 } }],
      "clips": [{ "id": "ca", "mediaId": "ma", "startBeat": 3.0,
        "sourceOffsetSamples": 0, "lengthSamples": 8570323, "fadeInBeats": 0, "fadeOutBeats": 8,
        "stretch": { "mode": "syncToProject", "originalBpm": 124.0 } }],
      "automation": [{ "param": "ea.lowGainDb", "points": [[363.5, 0], [364.5, -24]] }] },
    { "id": "tb", "name": "Música B",
      "effects": [{ "id": "eb", "type": "eq3", "params": { "lowGainDb": 0 } }],
      "clips": [{ "id": "cb", "mediaId": "mb", "startBeat": 356.0,
        "sourceOffsetSamples": 31200, "lengthSamples": 10048800, "fadeInBeats": 8, "fadeOutBeats": 0,
        "stretch": { "mode": "syncToProject", "originalBpm": 128.7 } }],
      "automation": [{ "param": "eb.lowGainDb", "points": [[363.5, -24], [364.5, 0]] }] }
  ],
  "transitions": [
    { "id": "x1", "type": "bassSwap", "fromClipId": "ca", "toClipId": "cb", "lengthBeats": 16 }
  ]
}
```

B toca a 124 ÷ 128,7 = 0,963 da velocidade original. A transição vai da batida 356 à 372, e os graves trocam na 364. Uma terceira música, de 90 BPM, entraria com corte seco e `"changes": [[804, 90]]` em `tempo`.

A montagem envia um grupo, “Emendar Música A e Música B”, nesta ordem:

1. `set_project_tempo` (124)
2. `add_track` e `create_clip` de cada música, já com `stretch` e fades
3. `add_effect` (`eq3`) nas duas faixas
4. `add_automation_points` para o grave de cada faixa
5. `set_transition` (**novo**), que cria ou muda a ficha

Também são novos `sync_clip_to_tempo` (muda `stretch` de um clipe que já existe), `remove_transition`, `set_tempo_change` e `remove_tempo_change`. O nome do parâmetro do EQ segue `engenharia.md` e é confirmado na F1-8.

## Alternativas

- **Um BPM para a mixagem toda:** só serve para músicas parecidas (pergunta 1).
- **Cada música no seu BPM, com ajuste só na emenda:** exige esticar com velocidade variável, que não existe, e mudança gradual de andamento.
- **BPM do projeto só como régua, com a velocidade pronta em cada clipe:** dispensaria as marcas, mas a partir do segundo grupo as batidas do projeto não seriam as da música. Mudar o BPM desalinharia tudo.
- **Mapa de todas as batidas no clipe:** acompanharia um baterista solto, mas também pede velocidade variável. Pode entrar depois, como campo opcional de `stretch`.
- **Só clipes e curvas, sem ficha:** mudar a duração exigiria adivinhar o que é transição, e o chat não teria o que citar.
- **Transição calculada pelo motor na hora de tocar:** criaria duas fontes para o mesmo som, e a pessoa não poderia ajustar o resultado.
- **Duas faixas alternadas, como dois decks:** visual mais compacto, mas o volume fixo e o EQ são da faixa, e inserir uma música trocaria todas as seguintes de lado.
- **Montar só a próxima:** cada música que avança criaria uma montagem automática, quase sempre em cima da última ação da pessoa.
- **Montar a fila inteira:** com 202 faixas, cada troca levou de 120 a 170 ms no motor, contra 30 a 53 ms com 42.
- **Montagem automática fora do desfazer:** o histórico do JUCE guarda posições em listas, e mudar o projeto por fora estragaria os passos antigos.

## Consequências

- O caminho até ouvir a primeira emenda não depende das curvas de volume nem de EQ.
- O fade é uma reta, então o meio de um crossfade pode soar cerca de 3 dB mais baixo. Se incomodar, a F1-18 passa a usar a curva de volume.
- Uma música feita em computador ainda pode ficar até 15 ms fora, por causa das marcas de 20 ms. Se a batida soar dupla, o próximo passo é refinar o ponto pelo próprio áudio.
- O cache pesa mais que o previsto no ADR 0004: 92 MB por música de 4 minutos, porque o arquivo é estéreo de 32 bits. Como o motor só solta os arquivos com o som parado, uma noite de música acumula cerca de 1,4 GB por hora. O limite precisa contar com isso.
- O histórico é linear. Com a música tocando, um passo que já tocou também segura os que vieram antes dele.
- Uma versão do app sem estes campos recusa o projeto novo, como já acontece com as curvas.

### Diferenças em relação a `engenharia.md`

Se este registro for aceito, o PR 1 atualiza o documento nestes pontos:

1. **Duração do clipe esticado:** o documento usa `lengthBeats`. Aqui fica `lengthSamples`, porque o esquema já o exige em todo clipe e a conferência contra o tamanho da mídia continua a mesma.
2. **RF-13:** diz que as transições usam volume e EQ automatizados. Aqui o volume usa fades, e só o EQ usa curva.
3. **RF-07:** promete desfazer e refazer ilimitados. Aqui há duas exceções: com a música tocando, não se desfaz o que já tocou; e o refazer se perde se o app precisar montar algo logo depois de um desfazer.
4. **Próxima que não está pronta:** entra a opção de adiar antes das três saídas do documento, que são sugestão.
5. **Transição padrão:** a tabela da Sala a trata como definida, mas a decisão 2 ainda está em aberto. A pergunta 2 resolve.

## Divisão em pull requests

| PR | Entrega | Depende de | Linhas |
| --- | --- | --- | --- |
| 1 | `stretch` no clipe: modelo, comandos, contrato, salvamento | – | 600 |
| 2 | Motor toca o arquivo esticado no lugar certo e não corta o som ao trocar | 1 | 500 |
| 3 | `mix/`: escolhe os blocos, alinha, confere e monta crossfade e corte seco. Um programa de teste junta duas músicas do PC em um WAV | 1; o teste final, 2 | 750 |
| – | **Escuta 1: o dono do projeto ouve o WAV com duas músicas dele, a até 6% uma da outra** | 2 e 3 | – |
| 4 | Ficha `transitions` e mudança de tipo e duração | 3 | 500 |
| 5 | Marcas de andamento e corte seco entre velocidades, com salvar, reabrir sem cache e recuperar | 2 e 3 | 750 |
| 6 | Esticar em segundo plano, com cache limitado (parte 2 da F1-17, #69) | 1 | 800 |
| 7 | Troca de graves | 4 e a curva de EQ (F1-8, parte 2) | 250 |
| 8 | Trocar a próxima, desfazer e refazer enquanto toca, com adiamento | 4, 5 e 6 | 800 |
| 9 | Ligação na tela provisória, com tipo e duração | 7, 8, análise no app (F1-16, 3B) e limitador (#152) | 500 |
| – | **Escuta 2: no app, trocando a próxima com a música tocando** | 9 | – |

- **Menor caminho até ouvir: 1, depois 2 e 3 em paralelo.** O programa de teste usa a análise e o esticador que já estão na `main`, sem tela nem cache. Se o limitador ainda não tiver entrado, o WAV sai 8 dB mais baixo, porque esticar aumenta os picos.
- **Em paralelo:** o 6 pode andar junto com 2 e 3, e depois com 4 ou 5. O 4 e o 5 mexem nos mesmos arquivos de `core/` e `contract/`, então vão um depois do outro.
- As linhas são estimativas, com testes.

## Provas

Programas descartáveis, fora do repositório, em Release no Windows, com o código da `main`.

- **Alinhamento:** 300 pares por caso, de 100 a 140 BPM, com batidas arredondadas para 20 ms e grade `Steady` pelo `buildBeatGrid` real. A simulação supõe que a análise só erra no arredondamento.
- **Esticador:** três pares passaram por `stretchWav`. O erro medido no áudio ficou a até 0,25 ms do calculado. Apagar e refazer deu arquivos idênticos, byte a byte.
- **Motor:** com a música atual tocando em uma saída simulada, 12 trocas da próxima por um arquivo novo, encurtando a atual, e 12 voltas, conferidas amostra por amostra. Com a mídia mantida na lista, a atual saiu inteira com 2, 42 e 202 faixas. A nova só perdeu o começo quando a troca veio 200 ms antes ou menos. Com quatro simulações ao mesmo tempo, a troca levou até 0,3 s com 42 faixas e 0,8 s com 202, e a pausa ao tirar a mídia da lista chegou a 260 ms.

**Não verificado:** música de verdade, Linux, placa de som, faixas com EQ e arquivos longos no teste do motor, e se 6%, 35 ms, 3 s e 16 batidas soam bem.
