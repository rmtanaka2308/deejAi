# 0016. Como uma música da Sala toca com as partes separadas

- Estado: Aceita
- Data: 2026-12-27, com duas mudanças: [o mashup como ponte](#mudança-de-28122026-o-mashup-como-ponte-536), aprovada em 2026-12-28, e [todo mashup novo liga as duas músicas](#mudança-de-31122026-todo-mashup-novo-liga-as-duas-músicas), decidida em 2026-12-31

Substitui o item 5 da decisão do [ADR 0015](0015-stems-com-demucs.md) (quatro faixas por música). O resto dele continua valendo.

## Resumo

- Cada música continua sendo **uma peça só** na fila. O app não a divide em quatro.
- **Mashup:** o app junta a voz de uma música com a base de outra em um arquivo pronto e o põe entre as duas na fila ([mudança de 31/12/2026](#mudança-de-31122026-todo-mashup-novo-liga-as-duas-músicas)). Dali em diante, ele é uma música como as outras: move, remove, desfaz, salva e reabre.
- **Troca por stems:** o app prepara antes uma cópia da música em que as partes entram e saem na hora certa. Fora da troca, o som é o da gravação original.
- Se as partes não ficarem prontas a tempo, toca a troca de graves de hoje. Nunca há silêncio por causa disso.
- O mashup não depende da troca por stems, então pode sair primeiro. É o caminho mais curto até 31/12/2026.
- **O preço:** voz e base de um mashup não têm volumes separados para mexer. Mudar algo, como deixar a voz mais alta, é preparar o arquivo de novo, em segundos.

## O que o dono do projeto decidiu (27/12/2026)

| Pergunta | Decisão |
| --- | --- |
| 1. O mashup pode ser uma música pronta, sem voz e base em faixas separadas? | **Sim.** Trocar a voz ou a base refaz o arquivo. Abrir em faixas no Estúdio pode vir na 3A |
| 2. Na primeira versão, dá para ouvir o mashup direto na fila, sem a prévia separada do desenho? | **Sim.** A prévia vem com a tela completa (F3B-11), porque tocar com a Sala tocando pede uma segunda saída de som, que ainda não existe |
| 3. Na troca por stems, quando mudam os “outros” (guitarra, teclado e o resto)? | **No meio, junto com o baixo.** Baixo e acordes da mesma música ficam juntos |
| 4. Quanto dura a troca por stems, se a pessoa não escolher? | **16 batidas**, 8 s a 120 BPM. A de 32 continua à escolha |

## Contexto

A troca por stems precisa de até quatro sons por música, cada um com o seu volume. O mashup soma pedaços de duas músicas. Hoje, tudo conta com uma entrada, uma faixa e um clipe:

| Onde | O que supõe |
| --- | --- |
| `room/Timeline.h:29`, `mix/MixSong.h:10` | Uma música é uma faixa com um clipe, por definição |
| `room/Timeline.cpp:239-273` | Lê a mixagem achando a entrada pelo `clipId`. Outro clipe seria ignorado |
| `room/Timeline.cpp:602-687` | Compara, cria e remove músicas pelo `clip.id` e pela faixa dele |
| `core/ProjectModel.h:199-201` | A entrada tem um `clipId`, e cada clipe é de uma entrada só |
| `core/CommandExecutor.cpp:647-650` | O clipe toca a mesma mídia da entrada |
| `core/CommandExecutor.cpp:753-769` | Sem o clipe, a entrada sai da fila |
| `core/CommandExecutor.cpp:545-548` | Um clipe sai por uma transição e entra por uma |
| `room/Room.cpp:104`, `583-613`, `1669-1679` | Guarda um clipe e uma faixa por entrada, para desfazer, remontar e remover |
| `room/SongSound.cpp:30` | O desenho do som sai de um clipe e de uma curva de volume |
| `audio/PlaybackEngine.cpp:390-468`, `media/ProjectStretches.h:68` | O arquivo a tocar é achado por mídia e velocidade |

O limite de músicas montadas (#273) conta músicas, mas o app ainda não o liga (`app/App.cpp:577`). Hoje a fila inteira fica montada, uma faixa por música.

## Decisão

### 1. Uma entrada, uma faixa, um clipe, e o som das partes em um arquivo

É a ideia do [ADR 0004](0004-time-stretch-pre-renderizado.md): o projeto guarda o que se quer ouvir, e o app prepara o arquivo antes.

| | A. Quatro faixas a música inteira | B. Faixas extras só na troca | **C. Arquivo preparado (escolhida)** |
| --- | --- | --- | --- |
| Faixas | 4 por música: 44 com 11 montadas, mais as que já tocaram | 1 por música, e até 8 a mais por troca, que ficam na mixagem salva | 1 por música |
| Código (estimativa) | ~5.400 linhas: refaz quase toda a tabela acima | ~4.900: a música ganha clipes ajudantes, que toda edição precisa levar junto | ~4.100 (PRs 6 a 11). O mashup não muda o modelo |
| Risco | Alto em desfazer, reabrir e montar | Alto na passagem entre original e partes e em cada edição | Médio: o arquivo precisa ficar pronto a tempo |
| Disco, 4 min, 48 kHz | ~370 MB por velocidade | Até ~370 MB por velocidade, se as partes forem preparadas inteiras | ~92 MB por versão, e duas versões por música em outra velocidade ou tom |
| Mexer nas partes ao vivo | Sim | Só na troca | Não: refaz o arquivo |

O disco sai da conta do WAV estéreo de 32 bits, porque o motor não lê o FLAC do cache de stems.

A alternativa A caiu pelo tamanho da mudança e pelo risco em desfazer e reabrir. O número de faixas pesa menos, porque uma fila longa de hoje também pode passar das 32 da RNF-03.

### 2. O mashup é uma música importada

O app grava um WAV de 24 s e o entrega ao caminho que já importa qualquer arquivo.

- **Como é feito:** voz com volume igualado, na velocidade e no tom da base, mais a base. A base é o original menos a voz. Os dois trechos começam no primeiro tempo de um compasso e vêm de `mix::suggestMashups` (#447).
- **Na fila:** entra no fim, com o lugar fixo para a ordem automática não o mover. A entrada e o lugar são um passo só de desfazer. Os comandos já existem, mas a Sala ganha uma entrada própria para isso: a de hoje não fixa o lugar e, com o aleatório ligado, sorteia um. Desde 31/12/2026, nenhum mashup novo vai para o fim ([mudança](#mudança-de-31122026-todo-mashup-novo-liga-as-duas-músicas)).
- **Nome:** “Voz de X com a base de Y”, gravado também no título do WAV. O nome da entrada troca `/` e `\`, que o projeto recusa.
- **Mover, remover, desfazer, salvar e reabrir:** iguais aos de uma música. O arquivo fica em `media/` e não depende de `stems/`.
- **Trocas com as vizinhas:** a análise comum calcula as batidas. Se ela não confiar em 24 s de música, entra a troca de 3 s. Uma troca usa no máximo metade da música, então a de 16 s não cabe.
- **A receita vem logo depois:** um campo opcional `mashup` na mídia, com as duas músicas, os trechos, a velocidade e o tom. Ele serve para trocar a voz ou a base e para o Estúdio abrir as faixas. Os mashups feitos antes dele tocam, mas não podem ser refeitos.

### 3. A troca por stems é um campo do clipe

`Clip` ganha um campo opcional, `stemLevels`, no lugar do `stem` previsto na F3B-05. Ele diz o volume de cada parte ao longo da música:

```json
"stemLevels": { "drums": [ { "sample": 9600000, "db": 0 }, { "sample": 9696000, "db": -120 } ] }
```

- Os pontos ficam em amostras do original, em dB. Entre dois pontos, o ganho segue uma reta, como nos fades. Parte sem pontos toca a 0 dB, e −120 dB é silêncio.
- Um comando, `set_clip_stem_levels`, muda o campo e entra no desfazer.
- O mesmo campo diz “só a voz” ou “sem a voz”, o que o Estúdio pode usar em faixas separadas.
- O arquivo preparado depende da música, da velocidade, do tom e desses volumes.

**Quando usa stems:** só no trecho da troca. No resto, o arquivo é igual ao original. Para isso, “outros” é calculado como **o original menos voz, bateria e baixo**, e não lido do cache. Com tudo a 0 dB, a soma devolve o original, sem emenda. Para a diferença ser zero de verdade, a conta parte do original e soma só as mudanças de volume. O volume que o cache baixou (`gainDb`) é devolvido antes da conta.

**Mudar a próxima música** refaz o arquivo da que toca, porque a saída dela muda. O que já se ouve não muda (ver [O que foi medido](#o-que-foi-medido)).

### 4. A receita da troca

Vale para músicas que já podem tocar juntas no ritmo, como na troca de graves.

| Trecho | 16 batidas | 32 batidas | Entra | Sai |
| --- | --- | --- | --- | --- |
| Começo | 0 a 4 | 0 a 8 | Bateria | Voz |
| Meio | Baixo em 1 batida, na 8. Outros de 6 a 10 | Baixo em 1 batida, na 16. Outros de 12 a 20 | Baixo e outros | Baixo e outros |
| Fim | 12 a 16 | 24 a 32 | Voz | Bateria |

- Nunca há duas vozes, e os dois baixos só se cruzam por 1 batida. As duas baterias soam juntas do começo ao fim, no mesmo ritmo.
- A 120 BPM, as durações são 8 e 16 s. Em outra velocidade, valem as batidas.
- “Próxima” não usa stems, porque não há tempo para preparar.

### 5. Quando as partes não ficam prontas

1. A troca por stems é pedida, e o app separa e prepara em segundo plano. Enquanto isso, a música toca pelo arquivo comum.
2. A decisão é a de hoje: 2,5 s antes da troca (`room/Timeline.cpp:19` e `368-372`). Sem o arquivo, a Sala monta a troca de graves. Se ela também não couber, valem as alternativas do ADR 0009.
3. A escolha da pessoa fica guardada ([ADR 0013](0013-escolha-de-transicao.md)) e volta a valer se houver tempo.
4. **Rede de segurança no motor:** um clipe com `stemLevels` e sem o arquivo toca o arquivo comum. Hoje, um clipe sem o arquivo da velocidade fica mudo.
   - **O comum vem primeiro.** Com velocidade ou tom mudados, o app prepara o arquivo comum antes do das partes. Ele fica guardado enquanto a música toca ou está entre as próximas, mesmo depois de o outro entrar. Sem isso, mudar a fila ou desistir da troca deixaria a música muda enquanto o arquivo novo é feito. Na velocidade e no tom originais, o comum é a própria gravação.
   - **Volume:** no trecho da troca, que vai do primeiro ao último ponto de cada ponta, entra um fade reto. Um clipe com volume fixo a música inteira, como “só a voz”, fica mudo até o arquivo existir, porque o comum tocaria a música toda.
   - **Arquivo que fica pronto no meio da troca:** só entra quando ela acaba, para o som não mudar de repente.

### 6. Projetos salvos

| Caso | O que acontece |
| --- | --- |
| Projeto antigo no app novo | Abre e é gravado igual. `formatVersion` continua 1 |
| Projeto novo em versão antiga do app | Com mashup sem receita, abre. Com `stemLevels`, `mashup` ou o tipo `stemSwap`, é recusado, como nos ADRs 0013 e 0014 |
| `stems/` apagada | O mashup não nota. Uma troca já preparada continua tocando |
| `stems/` e o arquivo preparado apagados | O app separa de novo em segundo plano. Até lá, vale a rede de segurança |

### 7. Thread de áudio

Nada novo. O motor continua lendo um arquivo comum por música, escolhido na thread de mensagens. Separar, somar e esticar rodam em trabalhos de segundo plano.

## O que foi medido

Windows, fora do repositório, com o PC em uso. Tempos de uma execução.

| Pergunta | Resultado |
| --- | --- |
| A soma das quatro partes do Demucs tem o volume do original? (120 s de música CC BY 3.0) | Quase: diferença mediana de 0,02 dB e máxima de 0,15 dB, em janelas de 0,5 s |
| Dá para passar do original às partes sem emenda? | Em 0,4% de 5.220 pontos, o degrau passou do maior degrau natural da música ali perto, em até 1,6 vez |
| E com “outros” calculado pela subtração? | Diferença zero com tudo a 0 dB |
| Mudar o fim de uma música altera o começo do arquivo esticado? (60 s sintéticos, quatro velocidades) | Só a partir de 103 a 116 ms antes da mudança. Antes disso, os bytes são iguais |
| Quanto custa somar 4 min de partes? | 0,13 s na memória, sem ler nem gravar |

**De outros trabalhos:** esticar 4 min levou 3,8 a 3,9 s ([F1-14](../relatorios/f1-14-time-stretch.md)) e 6,8 s na medida do #449. O teste “Changing the speed of the song that is playing leaves no gap” já cobre a troca de arquivo de uma música que está tocando.

**Suposições, a provar nos PRs:**
- a troca de arquivo com `stemLevels` no motor real, inclusive com a mudança de tom do #449;
- o tempo total com leitura do FLAC e gravação;
- a análise das batidas em um mashup de 24 s;
- o arquivo comum sempre à mão quando a fila muda com uma música em outra velocidade;
- as linhas de código das tabelas.

**Só ouvindo:** as duas baterias juntas, a voz saindo no meio de uma frase, restos da voz na base, o volume da voz sobre a base e se 24 s de mashup bastam. Com uma troca de 8 s de cada lado, sobram uns 8 s dele sozinho.

## Alternativas

A e B estão na tabela da decisão. A só ganharia se a pessoa precisasse mexer em cada parte com a música tocando, o que é do Ao vivo (fase 2). Para o Estúdio, `stemLevels` já permite quatro faixas, uma por parte, sem mudar a Sala.

## Consequências

- **Fica melhor:** fila, desfazer, limite de músicas montadas e reabertura continuam com as mesmas regras. O mashup não espera a F3B-02 nem a F3B-05.
- **Fica pior:** cada mudança na troca refaz um arquivo de cerca de 92 MB, e o limite de 2 GB do cache enche mais rápido. Com duas versões por música, cabe perto da metade das cerca de 21 músicas de hoje.
- **Observar:** se a fila mudar muito perto da troca, a troca de graves vai aparecer mais do que a pessoa espera.

## Mudança de 28/12/2026: o mashup como ponte (#536)

Aprovada pelo dono do projeto em 28/12/2026. Vale no lugar do que está acima quando as duas músicas do mashup são vizinhas na fila. Nos outros mashups, nada muda. Desde 31/12/2026, [todo mashup novo é assim](#mudança-de-31122026-todo-mashup-novo-liga-as-duas-músicas).

Depois de ouvir a primeira versão, ele pediu que o mashup ligue as duas músicas, A e B: a voz de A continua de onde estava, agora sobre a base de B, e no fim B segue de onde a base parou. O mashup continua sendo um arquivo pronto e uma entrada comum da fila. O que muda é o que está em volta:

| | Decidido em 27/12 | Quando A e B são vizinhas |
| --- | --- | --- |
| Lugar | No fim da fila | Entre A e B |
| Trechos | O mais forte de cada música | A voz, perto do fim de A. A base, perto do começo de B |
| Volume da voz | Igualado ao da base | O que ela tinha em A, para não mudar no meio da frase |
| Trocas com as vizinhas | As comuns | Nenhuma: A sai onde a voz começa, e B entra onde a base terminou |
| Se ficar pronto tarde demais | Entra no fim da fila | Fica fora da fila, e o app diz por quê |
| Se A e B se separarem durante o preparo | Não muda nada | Fica fora da fila, e o app avisa (decisão de 29/12/2026) |

A mudança de 1 ou 2 semitons na voz continua aceita, com preferência para os pares sem mudança.

**Como funciona**

- **Receita:** é a prevista no item 2, com três campos a mais: o volume de cada parte e a marca `bridge`, que separa a ponte dos outros mashups.
- **Volume:** o arquivo já traz a voz no volume em que A toca e a base no volume em que B toca, e a faixa do mashup fica em 0 dB. Assim o nível é o mesmo dos dois lados de cada emenda, seja qual for o volume de A e de B, e a faixa nunca passa do limite de 12 dB. A soma das duas partes pode passar do máximo no arquivo, que é em ponto flutuante e não corta nada. Quem a segura é o limitador do master, como em duas músicas que tocam juntas.
- **Emendas:** a fila não guarda nada novo. Cada vez que a Sala monta a mixagem, ela olha quem está ao lado do mashup marcado. Depois de A, ele entra no ponto em que a voz dele começa em A. Antes de B, ela entra no ponto em que a base dele terminou. As duas passagens duram 5 ms, só para não estalar. Cada lado é decidido sozinho: sem A, ou com outra música no meio, ali volta a troca comum, e a emenda com B continua. Por isso mover, remover, desfazer, refazer, salvar e abrir não precisam de regra própria.
- **A voz nunca volta para trás:** o mashup pode aparecer depois de A quando ela já passou do ponto dele, por exemplo com refazer, ou ao tirar uma música que estava entre os dois. Então ele entra no meio, onde a voz de A está. Se sobrariam menos de 8 s dele, a troca é a comum: A toca até o fim dela, e o mashup vem depois, inteiro. Os 8 s são para ajustar ouvindo.
- **Transições:** entre A, o mashup e B não há troca própria para a ponte nem para `set_transition` da IA. A transição que a pessoa tinha escolhido entre A e B fica guardada e volta se o mashup sair dali; na tela, abrir o editor em B permite voltar diretamente a uma transição comum entre A e B tirando a ponte no mesmo passo de desfazer (#554).
- **Velocidade:** o mashup e B tocam na velocidade que mantém o andamento em que A está soando, dentro dos 6% do [ADR 0009](0009-transicao-entre-musicas.md). Se A já estava perto desse limite, o andamento pode mudar um pouco na emenda. Se o arquivo naquela velocidade não ficar pronto, a música segue do mesmo ponto, na velocidade dela.
- **Ordem automática e aleatório:** as três músicas ficam juntas.
- **“Próxima”:** durante o mashup, B segue de onde a base está naquele instante. Durante A, a troca até o mashup é uma comum, e ele entra do começo. Se ela ainda estivesse acontecendo no ponto do mashup, a voz seria ouvida nos dois, então ele espera e entra naquele ponto.

**O preparo.** Só se sabe onde alguém canta depois de separar a voz, e separar é o que demora. Por isso o app separa primeiro só os últimos 48 s dos lugares em que A pode sair e escolhe ali o trecho mais cantado. Se ninguém canta, separa o dobro, até acabar a música. A base é separada só no trecho que toca.

- Tempo das separações, uma vez, no Windows, com o separador em Release: 23 s para 48,5 s de voz e 14 s para 24 s de base, **37 s ao todo**. Um mashup comum, com 24,5 s de voz, levaria 30 s.
- Em 13 músicas de verdade, medidas fora do repositório, alguém canta nos últimos 48 s de todas, e em 11 delas sem pausa longa. Com 36 s, três ficariam com um trecho pior ou sem nenhum.

**A continua tocando durante o preparo.** Quando ela passa do trecho escolhido, o app procura outro mais adiante. Se não há, para ali mesmo e avisa. Com o arquivo já sendo montado, a conferência fica para a hora de ele entrar na fila. Essa montagem não espera a análise de outras músicas, que levaria mais do que o tempo que falta. Um pedido feito com A já terminada não tem o que ligar, então é recusado (até 31/12/2026, o mashup ia para o fim da fila).

**Se A e B deixarem de ser vizinhas durante o preparo,** o mashup fica fora da fila, e o app avisa. A fila não muda, e o que já foi separado serve para outro pedido. O dono do projeto decidiu isso em 29/12/2026 (#595), no lugar da regra anterior, em que ele ia para o fim da fila: ali parecia uma música avulsa e levou a pessoa a ouvir a mesma passagem duas vezes. A ordem automática e o aleatório mantêm A e B juntas nesse tempo, então só um pedido as separa.

**O que foi considerado:** guardar na fila ou no clipe o ponto em que A sai e o ponto em que B entra. Cada edição da fila teria de acertar esses pontos, e um esquecimento deixaria um buraco ou um trecho repetido. Eles saem da receita, que já vai junto com a mídia.

**Só ouvindo:**

- as duas emendas, com as três músicas na própria velocidade e com A mais rápida ou mais lenta;
- com velocidades diferentes, a voz pode baixar até 7% na passagem de A para o mashup, porque o som esticado não é igual ao original;
- a pequena mudança de andamento quando A já tocava perto do limite de 6%;
- se a voz perto do fim de A e a base perto do começo de B são bons lugares, e se uma voz com pausas longas ainda agrada.

## Mudança de 31/12/2026: todo mashup novo liga as duas músicas

Decisão do dono do projeto em 31/12/2026: o mashup que alguém escolhe, na tela ou pelo chat, é **sempre** a passagem da voz para a base. Nenhum mashup novo vai para o fim da fila. O modo automático não muda, porque já escolhia só vizinhas.

| Caso | O que acontece |
| --- | --- |
| A base vem logo depois da voz | Como antes: voz, mashup, base |
| A base está em outro lugar da fila | Ela vai para logo depois da voz, na hora do pedido, e o mashup entra entre as duas |
| A base já está ligada à música seguinte por outro mashup | As músicas ligadas vão junto com ela |
| A voz já continua em outro mashup, ou a base já vem de outro | O pedido é recusado e diz para tirar aquele mashup primeiro |
| A voz já passou do ponto, ou a base já tocou ou está para começar | O pedido é recusado, com o motivo. A pessoa pode colocar a música de novo na fila |
| Mashup avulso salvo em um projeto antigo | Continua tocando onde está, como uma música comum |

**Como funciona**

- **Dois passos do desfazer:** “Juntar as músicas do mashup”, com a ordem nova, e depois “Adicionar mashup”. São separados porque o preparo pode levar minutos: a pessoa vê a ordem nova na hora e pode editar outras coisas nesse tempo. Assim, o primeiro desfazer tira o mashup e o segundo devolve a base ao lugar. Entre vizinhas só existe o segundo passo. Quando a IA também muda a fila no mesmo pedido, a ordem entra no passo do pedido.
- **Durante o preparo**, a ordem automática e o aleatório mantêm as duas juntas. Se o preparo falhar ou for cancelado, a ordem nova fica, e dá para desfazê-la. Se a pessoa desfizer a ordem antes do fim, vale a regra de 29/12/2026: o mashup fica fora da fila, com aviso.
- **O encaixe é medido na ordem nova**, com as duas já vizinhas e com os outros mashups em volta delas. O que não cabe é recusado antes de mexer na fila e de separar qualquer música.
- **Antes do primeiro Tocar**, até a primeira música da fila pode mudar de lugar, porque ninguém a ouviu.
- **O fim da fila não espera mais por um mashup** (#529, no [ADR 0010](0010-fila-da-sala.md)). Ele toca antes de uma música que ainda vem, então nunca é o que falta depois da última.

**Até onde vai a voz.** O pedido ganha dois campos opcionais. Sem eles, nada muda.

- `voiceEndSeconds` é o ponto do arquivo da voz em que o mashup termina, ou antes. Vem da linha da letra sincronizada que a pessoa escolheu. O app para no último compasso que cabe até ali e prefere acabar junto com o canto. O trecho pode ser baixo, porque foi a pessoa que escolheu. Da voz, o app só separa os 30 s antes desse ponto e, se ninguém canta neles, procura mais para trás.
- `short` pede o mashup mais curto que ainda serve, perto do mínimo de 20 s, em vez de até 30 s.

Um ponto fora da música, ou que não deixa 20 s de mashup, é recusado com o motivo. Como a voz ainda toca 8 s sozinha antes, o ponto mais cedo fica perto dos 28 s da música. No modo automático, a IA não pode usar esses campos, porque cada mashup começa depois, quando chega a vez dele.

**Só ouvindo:** se o fim cai bem no verso escolhido e se um mashup de 20 s ainda soa como uma passagem.

## Primeira versão para ouvir

**Indispensável:** a separação de verdade (F3B-03 e F3B-04), a mudança de tom (F3B-01, #449), a escolha do par (#447) e os PRs 1 a 4 abaixo.

**Pode esperar:** receita, prévia separada, escolha livre de trechos, chat, a tela em ondas e toda a troca por stems.

O maior risco para 31/12 é a F3B-04 (#435). Os PRs 1, 2 e 4 podem andar antes dela, com o separador falso dos testes.

## Divisão em pull requests

Tamanhos estimados, com testes.

| PR | Tarefa | Entrega | Espera por | Linhas |
| --- | --- | --- | --- | --- |
| 1 | F3B-06a | `media/`: monta o WAV do mashup a partir de dois trechos | F3B-01, F3B-03 | ~600 |
| 2 | F3B-06b | Liga `ProjectStems` ao app e põe o trabalho `separate_stems` no contrato, com progresso e cancelar | F3B-03 | ~400 |
| 3 | F3B-06c | Aviso de uso pessoal, download do modelo e o separador de verdade no app | 2, F3B-04 | ~500 |
| 4 | F3B-06d | Ação “Mashup” provisória na Sala: escolher voz e base, progresso, cancelar e entrar no fim da fila (desde 31/12/2026, entre as duas músicas). **O dono do projeto ouve quando os PRs 1 a 4 estiverem juntos** | 1, 2, #447 | ~700 |
| 5 | F3B-06e | A receita na mídia | 4 | ~500 |
| 6 | F3B-05a | `stemLevels`: modelo, comando, contrato e salvamento | F3B-02 | ~700 |
| 7 | F3B-05b | `media/`: prepara e guarda o arquivo com as partes, com o comum primeiro | 6, F3B-03 | ~800 |
| 8 | F3B-05c | Motor: acha o arquivo e tem a rede de segurança. Testa a troca de um arquivo de partes por outro, e pelo comum, com a música tocando em outra velocidade | 7 | ~400 |
| 9 | F3B-13a | O tipo `stemSwap` no modelo, no contrato e no salvamento, e a receita em `mix/`, com testes de som | 6 | ~800 |
| 10 | F3B-12 | `room/`: monta a troca, decide a tempo, cai para a de graves e mostra a troca no desenho do som | 8, 9 | ~700 |
| 11 | F3B-13b | Tipo novo no editor e na ferramenta da IA | 10 | ~700 |

**Juntos:** o 1 e o 2 podem começar assim que a F3B-01 e a F3B-03 entrarem, e o 3 espera a F3B-04. Depois da primeira escuta, 5 e 6 em sequência, porque os dois mudam o modelo e o contrato. 7 e 9 podem andar juntos.
