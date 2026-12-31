# Transição, ordem das músicas e sugestões de mashup (`mix/`)

Biblioteca C++20 (alvo `mix`) que calcula como passar de uma música para outra (`Transition.h`), quais tipos e durações cabem entre elas (`TransitionChoices.h`), como as duas ficam no projeto (`TransitionBuild.h`), em que ordem a fila toca (`QueueOrder.h`) e quais pares experimentar em um mashup (`MashupSuggestions.h`). As contas partem das análises de `media/` (`AudioAnalysis`). Não leem arquivo, não guardam estado e não conhecem os comandos nem o motor. Do projeto, só usam o formato dos clipes, das curvas e da ficha da transição. As decisões estão no [ADR 0009](../docs/adr/0009-transicao-entre-musicas.md) e em “Sala simples”, no [engenharia.md](../docs/engenharia.md).

Ligar a montagem (F1-18) e a ordem (F1-19) à Sala vem depois.

## Transição (`Transition.h`)

`planTransition(saindo, entrando, opções, velocidade)` devolve um destes três planos:

| Plano | Quando | O que diz |
| --- | --- | --- |
| `AlignedTransition` | A segunda precisa mudar no máximo 6% de velocidade (0,94 a 1,06) | As duas tocam juntas: a velocidade da segunda e o ponto exato em que ela entra |
| `FadeTransition` | A diferença passa de 6% | A **Subida**: a primeira some no fim de um bloco enquanto a segunda sobe, na velocidade original. Diz onde cada curva começa e acaba e quando os graves da segunda entram |
| `Refusal` | Não dá para confiar na batida | O motivo e, quando é de uma só, qual das músicas |

`velocidade` é quantas vezes mais rápido que o original a primeira já está tocando (1 por padrão), porque dentro de um grupo ela pode estar esticada. A segunda acompanha a primeira como ela soa, e os 6% contam sobre o original da segunda. Em um grupo de 120 BPM, uma de 126 passa para uma de 114 tocando junto.

Todas as posições são em amostras do original da própria música. As duas precisam ter sido analisadas na mesma taxa.

| Opção | Padrão | Significado |
| --- | --- | --- |
| `beats` | 16 | Tamanho da transição e dos blocos: 8, 16 ou 32 batidas |
| `sharedBeats` | 4 | Só na Subida: batidas da primeira em que as duas soam juntas. 2, 4 ou 8; o 8 pede blocos de 16 ou mais |

Argumento fora da faixa ou taxas diferentes lançam `std::invalid_argument`.

### Subida

| `sharedBeats` | A primeira some em | A segunda entra depois de | e sobe em | De 101 para 130 BPM |
| --- | --- | --- | --- | --- |
| 2 | 3 batidas | 1 batida | 3 batidas | 2,0 s |
| 4 | 5 | 1 | 6 | 3,4 s |
| 8 | 10 | 2 | 12 | 6,7 s |

A saída e a entrada contam nas batidas da primeira, e a subida nas da mais rápida das duas. Os graves da segunda entram ao longo de 1 batida da primeira, em volta do ponto em que ela acaba. O dono do projeto só ouviu a de 4 batidas, para uma música mais rápida e para uma mais lenta.

`volumeRise(início, fim)` e `volumeFall(início, fim)` dão a forma dessas curvas como pontos `[batida, dB]` da curva de volume do projeto. O volume segue seno ao quadrado, e a curva do projeto é reta em dB entre os pontos. Com 7 pontos ela fica a até 0,5 dB dessa forma, metade do 1 dB que se começa a notar em música. Uma busca numérica não achou jeito de fazer isso com 6. Abaixo de −40 dB ela só precisa continuar abaixo, porque a outra música, quase no volume cheio, cobre. As pontas são silêncio exato e 0 dB.

### Como a conta é feita

1. **Onde sair e entrar.** Sai no último bloco da primeira e entra no primeiro bloco da segunda. Blocos com algum compasso 20 dB abaixo da média da música não contam, porque ali ela já está acabando.
2. **Velocidade.** O BPM médio da música erra demais: um baterista varia e, onde o som não mostra um ataque claro, a análise marca as batidas de 20 em 20 ms. `fitBeats` passa uma reta pelas batidas da transição em cada música, e a velocidade sai da comparação das duas retas.
3. **Metade e dobro contam como iguais.** Uma música de 70 BPM entra em uma de 140 com velocidade 1, com uma batida da lenta para cada duas da rápida.
4. **Conferência.** Se algum par de batidas marcadas ficar a mais de 35 ms, o plano é recusado (`BeatsApart`), porque soaria como uma batida dupla.

### Limites conhecidos

- **Desencontro de até 23 ms.** Em 20.000 pares simulados, com batida perfeita e 16 batidas de transição, 1% passou de 13 ms e o pior chegou a 23 ms. O ADR 0009 mediu 15 ms em 300 pares. O erro vem do passo de 20 ms do modelo de batidas, que desde a #504 só sobra onde o som não mostra um ataque claro ([media/README.md](../media/README.md#batidas-no-lugar-do-som-beatattacksh)).
- **A conferência compara as marcas, não o som.** Se a análise marcar todas as batidas atrasadas ou no contratempo, o plano sai errado sem aviso.
- **A análise pode ler o dobro da velocidade.** Com um prato entre as batidas, músicas geradas de 70 e 90 BPM foram lidas como 140 e 180. A velocidade ainda sai certa, porque o dobro conta como igual. Mas, se for a primeira música, a transição dura metade do esperado.
- O dono do projeto aprovou ouvindo os limites de 6% e de 35 ms. O de 20 dB só foi testado com grades geradas por código.
- **A Subida abaixa o som no meio.** Pela conta das curvas, o volume somado cai cerca de 6 dB nos pares aprovados e até 7,7 dB quando a segunda é mais lenta.

## O que cabe entre duas músicas (`TransitionChoices.h`)

`transitionChoices(saindo, entrando, bpm, ponto)` recebe de cada música a análise e o clipe como está no projeto, e diz o que a pessoa pode escolher ao abrir uma transição, no formato que a tela espera (`TransitionChoice`, em `ui/room/state.ts`), e o que o app usa quando ninguém escolhe (`best`). Serve sozinha: quem monta a transição pega o tipo e a duração daqui, e cada duração já traz o plano de `planTransition`.

| Como as músicas se encontram | O que cabe | O que o app usa |
| --- | --- | --- |
| Tocam juntas | Troca suave e troca de graves, em 8, 16 ou 32 batidas | Troca de graves em 16. Em 8 se os tons não combinam ou se falta o tom de uma delas |
| Velocidades distantes | Subida, em 2, 4 ou 8 | Subida de 4 |
| Não dá para alinhar | Só a troca suave de 3 s, sem alinhar | A troca suave de 3 s |

O corte seco cabe sempre, não tem duração e nunca é o que o app usa.

- **Só oferece o que a montagem aceita.** A conta chama `planTransition` com blocos de 8, 16 e 32. O de 16 decide como as músicas se encontram. Se ele não cabe, decide o de 32 e, por último, o de 8.
- **No máximo metade de cada música.** Uma troca não passa da metade do que cada uma toca, senão a música ainda estaria entrando na hora de sair. No botão “Próxima”, isso vale só para a que entra (veja abaixo). As durações maiores somem, e o motivo diz qual música é curta. Se nenhuma sobra, o app usa a troca de 3 s.
- **Duração usual (`usual`):** a da tabela. Se ela não cabe, a maior que seja menor que ela. Se só há maiores, a menor delas.
- **Batidas (`beats`)** contam na música que sai, como na ficha da transição. As da troca de 3 s dependem da velocidade e quase nunca são um número inteiro: 6,2 a 124 BPM.
- **Segundos (`seconds`)** são da passagem inteira como se ouve, arredondados, e só servem para ler. Na Subida, vão até a primeira acabar e a segunda estar inteira, já com os graves.
- **Textos prontos para a tela:** por que não há outras durações (`reason`), por que um tipo não pode ser usado (`blocked`) e por que o app escolhe aquele.

### Limites conhecidos

- **Não há Subida entre velocidades próximas.** `planTransition` alinha essas músicas e não tem outro plano para elas. O tipo aparece bloqueado, com o motivo.
- **Se 16 batidas não cabem e 8 cabem, o app usa 8**, mesmo quando a de 16 foi recusada pelos 35 ms. A de 8 passou na mesma conferência.
- **Custa cerca de 2 ms por par** com músicas de 4 minutos (Release, Ryzen 7 3800X). É pouco para uma transição, mas não para testar uma fila inteira.

## Como as duas ficam no projeto (`TransitionBuild.h`)

`buildTransition(saindo, entrando, bpm, escolha, ponto)` recebe de cada música a análise, o clipe e as curvas da faixa (volume e graves), e devolve o clipe e as curvas como devem ficar, mais o tipo e a duração da ficha. Sem escolha, monta a melhor de `transitionChoices`. Se a escolha não cabe, devolve o motivo. Não gera comandos: quem usa compara antes e depois e envia a diferença.

| Troca | Na que sai | Na que entra |
| --- | --- | --- |
| De graves | O clipe acaba no fim do bloco, com fade na segunda metade da troca, já sem os graves | Começa em um bloco dela, na velocidade da que sai, com fade na primeira metade, ainda sem os graves |
| Suave, alinhada | O clipe acaba no fim do bloco, com fade | Começa em um bloco dela, na velocidade da que sai, com fade |
| Subida | O clipe acaba no fim do bloco, e a curva de volume desce | Começa em um bloco dela, na velocidade original, e a curva sobe. Os graves só entram quando a outra acaba |
| Suave de 3 s | O clipe fica como está, com fade | Entra 3 s antes de a outra acabar, na velocidade original, com fade |
| Corte seco | Acaba onde a melhor troca acabaria | Entra nesse ponto. Se as velocidades são próximas, na da que sai |

- **Graves (`bass`):** é a curva `<id do efeito>.lowGainDb` da faixa. Se ela não está vazia, a faixa precisa do EQ que `bassEq(id)` descreve, com corte em 180 Hz. Quem usa escolhe o id e cria o efeito. O grave preso fica em −48 dB, o mínimo do EQ.
- **Os graves trocam de música ao longo de 1 batida da que sai.** As duas curvas são seno ao quadrado, a forma aprovada para a Subida, em 7 pontos. No meio, os dois graves somados ficam uns 3,5 dB mais baixos. Com retas em dB, seriam 21 dB, um furo.
- **No máximo metade de cada música.** Quem cuida disso é `transitionChoices`. A troca de 3 s encurta para também respeitar a metade.
- **Curvas da pessoa:** vão junto com a música, e só os pontos dentro da troca são substituídos. A troca parte do nível que a curva tinha ali. O volume fixo da faixa não entra na conta.
- **Áudio que acaba antes da última batida:** o fade ou a descida termina junto com ele, menos de uma batida antes.
- **O resultado já vem arredondado como o projeto guarda.** Montar de novo a partir dele não muda nada.
- **Pode ser montada em cima de outra troca**, de outro tipo ou com outra música. O que a antiga deixou nas curvas sai sozinho, mas os clipes precisam vir com todo o áudio que pode tocar, como `withoutExit` e `withoutEntry` os deixam. Com o clipe já cortado, a regra da metade pode mudar a troca.

Quem depois mover um desses clipes, ou mudar o andamento do projeto, precisa mover os pontos das curvas, porque eles são da faixa.

**Limite conhecido: a Subida tem um momento quase sem grave.** A primeira some antes de os graves da segunda entrarem. Os dois ficam ao mesmo tempo 20 dB ou mais abaixo do normal por cerca de 0,4 batida da primeira na Subida de 2, 0,8 na de 4 e 1,8 na de 8. Se o áudio da primeira acaba antes da última batida, soma-se o que falta. É a receita que o dono do projeto aprovou ouvindo a de 4. As de 2 e de 8 ele ainda não ouviu.

### Sair antes do fim: o botão “Próxima”

Com `ponto`, a música que sai não espera o fim dela. O ponto é uma amostra do projeto como se ouve, a mesma unidade de `Moment::entry`, da Sala. Vale igual em `transitionChoices` e em `buildTransition`.

- **Sai no próximo compasso**, mesmo que corte uma frase, por decisão do dono do projeto de 24/12/2026. A troca é do tipo de sempre, com 8 batidas juntas ou a Subida de 4. Os números estão em `kEarlyGrid`, `kEarlyBeats` e `kEarlyFadeBeats`, no `Transition.h`. Com `kEarlyGrid` em 8, sairia só no início de um bloco. Quem acha o lugar é `planEarlier`.
- **Nada muda antes do ponto:** nem volume, nem graves, nem o fim do clipe.
- **Se a troca de sempre já é a próxima**, ela fica como está, com a duração dela.
- **Sem compasso firme logo adiante,** a troca de 3 s começa no ponto. Também é assim quando não dá para alinhar.
- **Metade de cada música:** aqui a regra vale só para a que entra. A que sai pode ter tocado pouco, mas termina de entrar antes de sair, para as duas trocas não se cruzarem.
- **A próxima mantém a velocidade que o clipe dela já tem**, se as batidas ficarem a até 35 ms. Assim o arquivo esticado que está pronto serve. Senão, usa a velocidade da troca de sempre.

Dois cuidados de quem usa:

- **Recusar “Próxima” se, no ponto, a música atual já estaria baixando.** Senão a troca que está para começar é desfeita e vem um compasso depois. Na Subida, a atual começa a baixar 1 ou 2 batidas antes de a próxima entrar.
- **Guardar o ponto.** Montar de novo com o mesmo ponto dá a mesma troca. Sem ele, a música volta a tocar até o fim.

Quanto se espera no pior caso, do ponto até a troca começar e até a próxima ficar sozinha (a Sala soma 2 s). Se a atual ainda está entrando, soma-se o que falta para ela terminar.

| BPM da que sai | A troca começa | A próxima fica sozinha |
| --- | --- | --- |
| 90 | 2,7 s | 8,0 s |
| 124 | 1,9 s | 5,8 s |
| 174 | 1,4 s | 4,1 s |

### Tirar uma troca sem montar outra

Para quando a próxima música muda ou sai da fila. Quem usa também apaga a ficha da transição.

| Função | A música volta a |
| --- | --- |
| `withoutExit(música, fimDaMúsica)` | Tocar até `fimDaMúsica`, sem fade nem descida, com os graves dela |
| `withoutEntry(música, começoDaMúsica, batida, taxa, bpm)` | Tocar inteira a partir de `batida` do projeto, na velocidade original, sem fade nem subida. As curvas vão junto |

`começoDaMúsica` e `fimDaMúsica` são amostras do original: 0 e o fim do arquivo ou, na Sala, o ponto em que começa o silêncio do fim.

- **Pontos da pessoa:** os de fora da troca ficam todos. Os que a troca substituiu não voltam, porque ninguém os guardou.
- **A troca é reconhecida pela forma dos 7 pontos.** Se alguém mexeu em um deles, ela é tratada como desenho da pessoa e fica na curva.

## Ordem da fila (`QueueOrder.h`)

`orderQueue(fila, pesos)` recebe a música que toca e as que esperam, e devolve todas na ordem em que devem tocar, cada uma com o motivo (`OrderReason`). `describeSong(análise)` tira da análise o que a ordem precisa saber: velocidade, tom, energia média e o hash do áudio.

- **Música fixada (`pinned`)** fica no lugar. O lugar é quantas músicas tocam antes dela, então só diminui quando uma dessas toca ou é removida.
- **Música sem análise** espera no fim da fila. Sem batida confiável, fica fora dos grupos.
- **`seen`** diz quantas músicas, a partir da primeira, a pessoa já vê nessa ordem. Uma delas só sai do lugar se a troca valer a pena. Uma fila já ordenada volta igual.

### A próxima música para sugerir

`suggestNext(fila, pesos)` é para quem arruma a fila à mão (RF-39). Devolve a música que mais vale a pena tocar a seguir, com o motivo, ou nada. Não usa a primeira de `orderQueue`, porque aquela só é boa junto com o resto da ordem nova. Aqui a conta põe cada música na frente, mantém as outras na ordem em que estão e compara o custo da fila inteira.

- **Só sugere se o ganho for de pelo menos 10** (`moveCost`). Em empate, fica a que já está mais perto da frente. `seen` não influi.
- **Nunca sugere** música sem análise nem fixada. A conta não sabe quais músicas a reprodução já prendeu: quem chama marca essas com `pinned`.
- **Uma música fixada recua um lugar** quando a sugerida vem de trás dela.
- **Sem nada tocando,** pode sugerir a música que abre a fila.

A Sala usa esta conta em `room/Suggestions.*`, só para a próxima música. Votos ficam para a fase 2.

### Pesos

A ordem escolhida é a de menor custo somado. **Os números são sugestão, a acertar ouvindo**, e ficam todos em `OrderWeights`.

| Regra | Custo |
| --- | --- |
| 1. Velocidade | 150 a cada passagem entre grupos, ou de uma música sem batida confiável, e até 30 a mais conforme a distância. Dentro do grupo, até 2 para a música esticada ao limite de 6% |
| 2. Tom | 15 se não combina pela roda de Camelot, 7 se falta o tom de uma delas. Não conta na Subida |
| 3. Energia | 1 por dB de queda, 1,5 por dB além de 3, no máximo 14. Subir não custa. A primeira da fila paga pelo que está acima da mais fraca |
| Música repetida | 200 se tocar duas vezes seguidas, caindo a zero com 10 músicas entre as duas |
| Tirar do lugar uma música que a pessoa já vê | 10 |

Em um par de músicas, uma regra nunca pesa mais que uma unidade da regra acima dela.

### Exemplo de referência

Dez músicas inventadas, do teste “A queue of ten different songs”. Quando um peso mudar esta ordem, vale ouvir a nova. A fila chega em ordem alfabética e toca assim:

| Música | BPM | Tom | Energia (dB) | Como entra |
| --- | --- | --- | --- | --- |
| B | 92 | 5A | −17 | Abre a fila, por ser das mais fracas |
| D | 95 | 4A | −15 | Junto, a 0,97 da velocidade. O tom combina e a energia sobe |
| G | 90 | 12B | −16 | Junto, a 1,02. O tom não combina |
| I | sem batida | 8A | −20 | Troca curta, entre dois grupos |
| J | 62 | 7A | −14 | Troca curta, e começa o grupo seguinte |
| F | 122 | 8B | −13 | Junto: 62 e 124 contam como iguais |
| A | 124 | 8A | −12 | Junto, e o tom combina |
| C | 126 | 9A | −10 | Junto, e o tom combina |
| H | 128 | 2A | −9 | Junto, a 0,97. O tom não combina |
| E | 148 | 3B | −9 | Subida |

### Como a busca é feita

Testar todas as ordens só é possível com poucas músicas. A busca começa em várias ordens por velocidade e, se a pessoa já vê a fila, também na de agora. Em cada uma, muda de lugar uma música ou um grupo, ou toca um trecho de até 8 músicas ao contrário, sempre que isso baixa o custo. Depois continua só com a melhor, até nada mais baixar.

Os custos são milésimos inteiros. Assim a soma é exata, ordens igualmente boas empatam de verdade (e fica a de chegada) e o resultado é o mesmo no Windows e no Linux.

### Limites conhecidos

- **Nem sempre é a melhor ordem.** Comparada com todas as possíveis em 1.912 filas novas de 8 músicas, foi a melhor em 98%. O custo ficou em média 0,02% acima.
- **Tempo.** Com 200 músicas leva de 17 a 36 ms em Release (Ryzen 7 3800X). Com 500, 0,13 s; com 1.000, 1,4 s e uns 30 MB de memória. A pessoa sentiria a espera, então filas desse tamanho pedem outra solução.
- **A ordem prevê a transição pela velocidade média da música.** `planTransition` olha só as batidas da emenda e ainda pode recusar um par por falta de um bloco inteiro ou por batidas a mais de 35 ms.
- **Energia é a média da música toda**, então uma que começa fraca e termina forte conta como média.

## Sugestões de mashup (RF-40)

`suggestMashups` considera a voz de uma música sobre a base de outra. Inverter as duas gera outro par. Para o mesmo WAV importado várias vezes, vale a primeira análise utilizável. A batida precisa atender às mesmas condições da fila e o compasso precisa ter quatro tempos.

A base mantém a velocidade. A voz pode acelerar ou desacelerar até 6%, como nas transições, contando metade ou dobro uma vez. A função `semitonesToMatch` de `KeyShift.h` procura a menor mudança que faz os tons combinarem pela roda de Camelot, na ordem 0, −1, +1, −2, +2. Se faltar o tom ou nenhuma mudança servir, o par fica de fora.

Os dois trechos duram de 20 a 30 segundos no arquivo e terminam juntos ao tocar. A duração segue compassos inteiros da base, de preferência em grupos de quatro, o mais perto possível de 24 segundos. Para cada duração, a busca começa nos primeiros tempos marcados no início dos blocos de oito batidas. Descarta trechos com dois segundos seguidos a −60 dBFS ou menos e escolhe a maior média em dB, com preferência pelo trecho mais cedo em empate. A energia é da música inteira. Só depois de separar a voz e os instrumentos será possível conferir onde há voz.

Onde o som não mostra um ataque claro, as marcas da análise andam de 20 em 20 ms, então cada uma pode ficar até 10 ms longe da batida ([media/README.md](../media/README.md#batidas-no-lugar-do-som-beatattacksh)). Por isso elas só escolhem o trecho. O corte vai para a linha que passa pela média das marcas do trecho, no andamento da música, sem contar as que ficam a mais de 35 ms dela. O fim vem do começo mais a duração, e o trecho nunca sai do arquivo. Restam dois limites. Sem ataque claro, quando a batida dura um múltiplo exato de 20 ms, como a 100, 120, 125 ou 150 BPM, todas as marcas erram igual, e a média não corrige até 10 ms por música. Perto desses andamentos, ou de meio passo, como a 101,7 BPM, sobra uma parte desse erro. E a velocidade usa o andamento médio da música inteira: se ela acelera ou desacelera no trecho, as duas podem se afastar até o fim.

A nota só ordena os pares. A velocidade vale até 50 pontos e perde tudo ao chegar a 6% de mudança. O tom começa com 40 e perde 20 por semitom. A proximidade da energia média das músicas vale até 10 e cai a zero com 12 dB de diferença. As perdas são lineares. As notas dos trechos, explicadas abaixo, mudam esse total em até 10. Em cada rodada, entra o par de maior nota entre os que ainda não usaram nenhuma das duas músicas naquela rodada. Os demais disputam a próxima. Empates seguem a ordem de entrada, primeiro pela voz, depois pela base. Quem só mostra os primeiros pares passa `limit`: 200 músicas parecidas formam quase 40 mil.

**Notas dos trechos (RF-16, #137).** Tons que combinam não garantem que as notas soem bem juntas. Por isso, os acordes da análise (`harmony`) dos dois trechos são comparados em cada meio compasso da base, com a voz já no tom novo. A semelhança vai de 1 (as mesmas notas) a cerca de −0,33 (dois acordes sem nota em comum). Ela soma ou tira até 10 pontos. A partir de 0,5, a explicação diz que as notas também combinam; abaixo de 0, que podem se chocar. O par que se choca continua na lista, só que mais atrás. Se menos da metade do trecho tem notas claras, nada muda. As notas são da música inteira, porque a voz só é separada depois. Os limites ainda precisam ser conferidos ouvindo.

`matchMashup` responde por um par que a pessoa escolheu. Dá a mesma sugestão que `suggestMashups` daria naquele sentido, ou diz o que impede o par (`MashupObstacle`) e, quando o problema é de uma música só, de qual delas. Desde 31/12/2026 a Sala não a usa mais, porque todo mashup novo toca entre as duas músicas ([ADR 0016](../docs/adr/0016-musica-com-partes-separadas.md)) e quem responde é `matchBridge`.

`matchBridge` escolhe os trechos de um mashup que toca **entre duas músicas seguidas** (RF-39, #536): a voz da primeira continua sobre a base da segunda, que depois segue de onde a base parou. O par combina pelas mesmas regras, mas os trechos são outros. Quem a chama é a Sala (`room/Mashups.h`), para propor os pares, para aceitar o pedido e de novo depois de separar a voz.

- **Lugar:** a base é o primeiro trecho forte da música dela, e a voz, o último. Forte é até 6 dB abaixo do mais forte com a mesma duração, o que tira a introdução baixa e o final que some. Cada música ainda toca pelo menos 8 s sozinha. Sem lugar, a resposta é `NoPlace`, com a música que não tem. Se cada uma tem lugar, mas nunca com a mesma duração, é `LengthsDiffer`.
- **Voz:** quem chama dá um custo a cada trecho (`VoiceCost`). Zero é o ideal, e sem custo o trecho não serve. Ganha o menor e, no empate, a duração preferida e depois o mais perto do fim. Antes de separar a música, o custo só tira os trechos que já passaram.
- **O que a pessoa pediu (`BridgeLimits`):** com `voiceUntil`, a voz termina ali ou antes, o mais perto que os compassos deixam. Cada segundo antes desse ponto custa metade de um segundo sem canto, para o trecho acabar junto com a voz. Ele pode ser baixo, porque foi a pessoa que escolheu o lugar. Com `isShort`, vale a menor duração que serve, a partir de 20 s, e nada passa de 24 s se houver uma menor.
- **Onde alguém canta:** com a voz separada, `missingVoice` conta os segundos sem canto além das pausas comuns, que são 1 s antes da primeira frase e 4 s entre duas frases ou no fim. Só é canto o que passa de −60 dBFS e fica a menos de 20 dB da música inteira, porque o resto é sobra dos instrumentos. Com canto em menos de um quarto do trecho, ele não serve.

Falta conferir esses limites ouvindo. O dos 20 dB foi medido em 13 músicas de verdade: com 24, o trecho escolhido muda em uma delas, e com 28, em duas.

## Testes

`scripts/check.sh --so '^mix\.'`. Os testes da transição montam grades de batidas à mão e comparam o plano com os andamentos exatos, sem rodar o modelo. Os do que cabe entre duas músicas comparam as escolhas com `planTransition` em 200 pares aleatórios e conferem os segundos pela tabela do ADR 0009. Os da montagem passam o resultado pelo barramento e comparam a troca de 3 s com a da Sala. Os de som (`mix.sound.*`) geram músicas com um grave, uma voz e um pulso em cada batida, renderizam pelo motor e pelo esticador do app e medem o lugar e o volume dos pulsos, o grave de cada música, buracos e estalos. Os da ordem descrevem as músicas por velocidade, tom e energia, conferem cada regra e usam filas aleatórias, iguais em toda máquina. Um deles compara a ordem com o que `planTransition` faria. Os da sugestão refazem o custo da fila pela tabela de pesos e conferem que aceitar sempre melhora a fila em pelo menos 10. Os de desempenho só rodam em Release.
