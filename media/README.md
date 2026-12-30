# Leitura e decodificação de mídia (`media/`)

Biblioteca C++20 isolada (alvo `deejai_media`) que abre qualquer áudio ou vídeo suportado pelo FFmpeg, extrai apenas a faixa de áudio principal, reamostra/mixa para PCM float 32 bits na taxa pedida e grava o WAV resultante de forma atômica. Não conhece o modelo do projeto, o barramento de comandos nem o `JobManager` (essas ligações ficam para a parte 2 da F1-4).

## API pública (`MediaImporter.h`)

- Nenhum cabeçalho ou tipo do FFmpeg aparece na interface pública; a ligação com `libavformat`, `libavcodec`, `libswresample` e `libavutil` é `PRIVATE`.
- Ponto de entrada único: `deejai::media::decodeToWav(const DecodeOptions &options)` (nunca deve ser chamada na thread de áudio).
- **Entrada (`DecodeOptions`):**
  - `sourcePath`: caminho do arquivo de origem (suporta Unicode, emoji e caminhos longos `\\?\` no Windows).
  - `outputPath`: caminho do WAV de saída (nunca sobrescrito se já existir).
  - `targetSampleRate`: taxa de saída em Hz (padrão `48000`, faixa aceita `1000..768000`).
  - `onProgress`: retorno opcional `void(double)` no intervalo `[0, 1]`, chamado **somente** quando a duração da origem é conhecida, de forma monotônica.
  - `isCancelled`: predicado opcional `bool()`, consultado com frequência durante E/S, sondagem, demux, decodificação e cálculo do SHA-256.
  - `rebuildable`: para uma saída que quem chama apaga ou pode refazer. Não espera o disco confirmar a gravação.
- **Saída (`DecodeResult`):**
  - `DecodeStatus::Ok` com `DecodedMediaInfo`: `sampleRate`, `channels`, `durationSamples` (exatamente os quadros gravados no WAV), `sourceSampleRate`, `sourceChannels`, `codecName` (nome canônico do codec no FFmpeg, ex.: `mp3`, `flac`, `aac`, `alac`, `pcm_s16le`), `sourceSha256` (hex minúsculo de 64 caracteres dos bytes brutos da origem), `warningCount`, `warningSummary`, `truncated` e `usedRf64`.
  - `DecodeStatus::Cancelled`: cancelamento pedido antes da publicação atômica; nenhum arquivo temporário ou de saída fica no disco.
  - `DecodeStatus::Error` com `DecodeError` (`code`, `message`):
    - `InvalidArgument`: caminho vazio ou taxa de destino fora da faixa.
    - `FileNotFoundOrAccess`: origem inexistente, sem permissão, diretório ou arquivo não regular (ex.: FIFO).
    - `UnsupportedFormat`: formato não reconhecido, codec de áudio sem decodificador, arquivo de texto/legenda com extensão enganosa ou lista/referência externa bloqueada (HLS, DASH, concat, MOV drefs).
    - `NoAudioStream`: contêiner de vídeo válido sem nenhuma faixa de áudio.
    - `CorruptedData`: arquivo vazio (0 bytes), cabeçalho de mídia reconhecido mas ilegível, ou fluxo corrompido sem nenhum quadro de áudio útil decodificável.
    - `OutputAlreadyExists`: o arquivo de destino já existe (antes do início ou criado concorrentemente antes da troca atômica).
    - `WriteFailed`: falha ao criar, gravar, sincronizar ou publicar o arquivo de saída (inclusive pasta pai ausente ou disco cheio).
    - `InternalError`: falha interna de alocação ou invariante inesperado.

## Batidas no lugar do som (`BeatAttacks.h`)

O modelo marca as batidas em passos de 20 ms. Quando a batida dura um número inteiro de passos, como a 100, 120, 125 ou 150 BPM, todas as marcas erram para o mesmo lado, e nenhuma média corrige. Por isso, `analyzeBeats` leva cada marca para onde o som da batida começa:

1. **Achar o ataque.** Até 40 ms antes ou depois da marca, procura o ponto em que o som mais cresce. Mede de dois jeitos: pelo volume e pelas mudanças bruscas da onda, que mostram o estalo do bumbo por baixo de uma nota grave.
2. **Conferir com as vizinhas.** Olha até 17 marcas por vez. Para reconhecer uma batida regular, exige que pelo menos 8 marcas e 65% do trecho tenham um ataque a até 4 ms dela. A conta usa medianas para que alguns ataques errados não puxem a batida.
3. **Distinguir o chimbal do bumbo.** Se só as mudanças bruscas da onda indicarem uma batida regular, soma o crescimento da potência do som em volta dos ataques. Compara os 20 ms anteriores e posteriores a cada ponto. Se o crescimento mais que dobra de 7 a 40 ms depois, descarta essa indicação. Um chimbal fraco sobre um grave contínuo pode dar um estalo antes do bumbo.
4. **Mover e repetir.** A marca vai para o ataque dela ou para a batida regular quando outro som esconde o golpe. As marcas que já andaram ajudam as vizinhas. Assim, um trecho em que o modelo erra por vários segundos se acerta das pontas para o meio.
5. **Conferir o atraso das marcas restantes.** Um baterista pode variar o tempo e o modelo ainda assim marcar cada golpe com o mesmo atraso. A análise compara os ataques com as marcas originais. Quando 65% do trecho tem ataques nítidos a até um passo de 20 ms da diferença mediana, procura o golpe individual perto dessa posição. Se só der para confirmar um deslocamento comum maior que um passo, aplica esse deslocamento quando as duas medidas do som o sustentam. Até uma caixa que toca em batidas alternadas pode ajudar, se a diferença se repetir em pelo menos 8 marcas com precisão de 1 ms. Esses ajustes não alimentam a busca de uma batida regular.

Uma marca corrigida fica 1 ms antes do ponto encontrado, para que o corte preserve o golpe. Na dúvida, ou se a correção exigisse mais de 80 ms, fica onde o modelo a pôs.

O BPM da música sai de uma reta pelas batidas quando metade delas ou mais fica a até 5 ms dessa reta. Sem isso, é a média dos intervalos entre as batidas.

Erro das marcas a 100, 120, 125 e 150 BPM, com o modelo de verdade e música gerada por código, sem contar o 1 ms de antecedência:

| Som | Antes: média e pior | Depois: média e pior |
| --- | --- | --- |
| Bumbo seco | 10,2 e 30,5 ms | 0,2 e 0,7 ms |
| Bumbo que leva 20 ms para subir | 13,4 e 29,5 ms | 3,6 e 6,6 ms |
| Batida fraca com melodia por cima | 8,4 e 30,5 ms | 0,0 e 0,7 ms |

Em uma música de 4 minutos, isso leva de 45 a 100 ms, e a análise inteira, cerca de 15 s. O tempo cresce no ritmo da duração, mesmo quando o modelo erra um trecho longo.

Limites:

- **Ataque lento:** a marca fica alguns milissegundos depois do começo, onde o som já se destaca do resto.
- **Dois sons de mesma força a até 30 ms um do outro**, como uma palma dupla: não dá para saber qual é a batida, e todas as marcas podem ir para o primeiro. Se ele for bem mais fraco, vale o segundo.
- **Grave forte e chimbal adiantado.** Se o grave encobrir o ataque, parte das marcas pode ficar atrasada. Ao emendar com uma faixa corrigida, o desencontro pode aumentar mesmo que a transição seja aceita.
- **Baterista que varia muito ou bumbo lento:** a média melhora, mas algumas marcas podem ficar mais longe do golpe do que o modelo as pôs.
- **Marcas a mais:** as que o modelo põe entre duas batidas continuam lá. Com muitas delas, o BPM também pode errar.
- As constantes no começo de `BeatAttacks.cpp` só foram ajustadas com áudio gerado por código.

## Confiança da batida e blocos (`BeatGrid.h`)

`buildBeatGrid` recebe o que `analyzeBeats` e `analyzeKeyEnergy` acharam e responde a duas perguntas: dá para contar com a batida desta música, e onde começam os grupos de 8, 16 e 32 batidas usados para emendar duas músicas. É só uma conta, sem modelo nem arquivo.

A base é o **trecho regular**: 16 batidas ou mais, sem nenhum intervalo a mais de 12% da média dos anteriores, em que a duração de 16 batidas varia no máximo 2%. O andamento principal é o do trecho regular mais longo. Silêncio (abaixo de −60 dBFS) no começo e no fim da música não entra na conta.

`steadyShare` é a parte da música, de 0 a 1, dentro de trechos regulares no andamento principal. `pattern` resume o caso, e vale a primeira linha que servir:

| `pattern` | O que significa | Regra |
| --- | --- | --- |
| `NoClearBeat` | Não dá para contar com a batida: quase não há batidas, ou elas são irregulares | menos de 50% da música em trechos regulares |
| `TempoChanges` | Há batida, mas a velocidade muda ao longo da música | o andamento principal cobre menos de 90% dos trechos regulares |
| `LongGap` | Uma velocidade só, com um pedaço longo sem batida regular ou em outro andamento, como um final sem bateria | 8 s seguidos ou mais fora dos trechos regulares no andamento principal, inclusive um trecho regular em outro andamento |
| `Steady` | Uma velocidade só, do começo ao fim, sem trecho em outro andamento de 8 s ou mais | `steadyShare` de 0,9 ou mais |

O que não cabe em nenhuma linha também é `NoClearBeat`.

**Isto mede regularidade, não acerto.** Uma batida marcada sempre no contratempo, ou na metade ou no dobro da velocidade, também dá `Steady` e 1. Os limites são constantes no começo de `BeatGrid.cpp` e foram ajustados só com áudio gerado por código. O modelo também continua marcando batidas por alguns segundos depois que a bateria para (cerca de 4,5 s nos testes). Por isso o buraco sai menor do que é, e um bloco pode cair nesse pedaço.

Regras dos blocos:

- Só existem em compasso de 4 batidas e com `Steady` ou `LongGap`. Um 3/4 tem `beatsPerBar = 3` e nenhum bloco. `beatsPerBar` fica ausente quando nenhum tamanho de compasso cobre mais da metade das batidas dos trechos regulares no andamento principal. Batidas sem primeiro tempo marcado em volta contam contra.
- A contagem começa no primeiro primeiro tempo seguido por outro exatamente 4 batidas depois. As batidas antes dele ficam fora.
- A contagem recomeça depois de um buraco ou de uma batida que o modelo não marcou.
- A contagem também termina quando os primeiros tempos mostram outro compasso, e só recomeça em um compasso de 4. Ela termina no último primeiro tempo que ainda a seguia, então nenhum bloco entra no trecho em outro compasso. Vale quando aparece um destes sinais:
  - dois compassos seguidos do mesmo tamanho, de 3, 5, 6 ou 7 batidas. A exceção é 3 + 3 + 2, uma síncope comum em 4/4;
  - um compasso de 4 fora da contagem, sem que ela volte a bater logo depois;
  - primeiros tempos só fora da contagem até o fim do trecho regular.
- Um primeiro tempo isolado no lugar errado, compassos sem marca ou marcas a cada duas batidas não mudam a contagem. Se o modelo errar as marcas no trecho em outro compasso (por exemplo, marcar toda batida ou dividir um 5/4 em 3 + 2), ainda pode haver bloco ali.
- Blocos do mesmo tamanho não se sobrepõem. Sem batida seguinte no mesmo trecho regular, a última batida do bloco dura um período médio, sem passar do começo do próximo trecho regular nem do fim do áudio.
- Bloco sem todas as batidas é descartado, no fim da música ou antes de a contagem recomeçar.
- Entrada incoerente (batidas fora de ordem, repetidas ou negativas, duração ou taxa inválida) devolve uma grade vazia. Batidas no fim do áudio ou depois dele são ignoradas.

## Volume de cada música (`Loudness.h`)

Duas músicas com o mesmo pico podem soar com volumes bem diferentes. Para que todas toquem na mesma altura, `LoudnessMeter` mede o volume como o ouvido percebe, em **LUFS**, e `gainToTarget` diz quantos dB pôr no volume fixo da faixa para chegar ao alvo de **−14 LUFS** (`kTargetLufs`). A importação mede enquanto grava o WAV e devolve o ganho em `ImportResult::gainDb`. Quem o aplica é a Sala, ao montar a música ([ADR 0010](../docs/adr/0010-fila-da-sala.md)).

A conta é a da norma [ITU-R BS.1770-4](https://www.itu.int/rec/R-REC-BS.1770-4-201510-S/en): um filtro dá menos peso aos graves e mais aos agudos, como o ouvido, e a música é medida em blocos de 400 ms, um a cada 100 ms. Ficam de fora os blocos em silêncio (−70 LUFS ou menos) e os que estão 10 LU ou mais abaixo da média, para que uma introdução baixa não mude o resultado. Os testes usam os sinais da EBU Tech 3341, com a tolerância dela (0,1 LU).

- **Mono conta como dois canais iguais**, porque o motor toca o mesmo som dos dois lados. A norma, sozinha, daria 3 LU a menos, e toda música mono tocaria alta demais.
- **Outras taxas:** a norma só traz o filtro para 48 kHz. O código o converte para as outras, com diferença abaixo de 0,01 dB a partir de 44,1 kHz e de até 0,2 dB em 8 kHz.
- **Limite do ganho:** no máximo +12 dB (`kMaxLoudnessGainDb`), para não levantar o ruído de uma gravação quase muda. Por isso, música abaixo de −26 LUFS fica abaixo do alvo.
- **Sem volume:** silêncio, gravação quase muda ou menos de 400 ms de áudio não têm `integratedLufs`, e o ganho é 0.
- **`peakDbfs` é só uma estimativa** de quanto o limitador do master vai trabalhar. É a maior amostra do arquivo. O pico real, entre as amostras, pode ser um pouco maior, e esticar a música muda os picos depois.
- **Amostra estragada:** acima de +24 dBFS, a amostra vale como silêncio só nesta conta. O limite do `WavReader` é bem mais alto (+120 dB) e não muda, porque ele também altera o que o esticamento toca. Sem o limite daqui, uma única amostra ruim faria a música parecer altíssima, e o ganho quase a calaria.

## Análise completa e cache (`AudioAnalysis.h`)

`analyzeAudio` recebe o WAV que `decodeToWav` gravou e devolve batidas, grade com confiança, tom, energia, volume e harmonia por compasso. É o mesmo resultado de chamar `analyzeBeats`, `analyzeKeyEnergy`, `buildBeatGrid` e `analyzeChords` separados, com a média dos canais quando o WAV é estéreo, e `LoudnessMeter` com os canais como estão no arquivo. O volume sai da mesma leitura que junta os canais. O resultado fica em um arquivo, então a segunda vez não roda o modelo. Roda em segundo plano e nunca na thread de áudio.

**Acordes por compasso.** Cada primeiro tempo dentro do WAV inicia um trecho até o próximo ou até o fim do áudio. A introdução anterior à primeira marca fica de fora. Sem marcas, a lista fica vazia. Em cada trecho, a FFTW mede os picos de frequência entre 65 e 2.000 Hz. O perfil `chroma` reúne a força relativa das 12 notas, de Dó a Si, somando as oitavas. No silêncio, todos os valores são zero.

O campo `chord` só indica uma tríade maior ou menor quando suas três notas somam pelo menos 60% da energia dos picos, cada uma responde por pelo menos 8% e a vantagem sobre a segunda opção chega a 6 pontos percentuais. São limites conservadores para evitar adivinhar um acorde com notas ausentes ou ambíguas. O tom global não participa da escolha. Mesmo sem acorde, o perfil fica disponível.

**Quando o cache vale.** Cada música tem um arquivo `<SHA-256 do WAV>.json` na pasta recebida em `cacheDirectory`. Como o nome vem do conteúdo:

- arquivo trocado no mesmo caminho é analisado de novo;
- o mesmo conteúdo em outro caminho reaproveita o resultado;
- a mesma música importada em outra taxa é analisada de novo, porque as posições contam amostras daquele WAV.

**O que foi analisado é o que o hash descreve.** O hash e as amostras saem dos mesmos bytes, lidos uma vez só. A música é lida primeiro só para o hash, com pouca memória. Se não houver resultado guardado, ela é lida de novo, agora com as amostras, e vale o hash dessa segunda leitura. Se outro programa mudar o arquivo no meio, o resultado pode ser de um conteúdo misturado, mas nunca fica guardado com o hash de outro.

**Amostra danificada vale como silêncio.** NaN, infinito e valores mais de 120 dB acima do máximo viram silêncio dentro do `WavReader`, que a análise e o esticamento usam. A regra existe só ali (a medida de volume tem ainda um limite próprio, mais baixo): uma amostra estragada que não impede de tocar também não deixa a música sem análise. O hash continua sendo o dos bytes do arquivo.

**O cache nunca é fonte de erro.** Um arquivo só é aceito se:

- escrever de novo o que foi lido der exatamente os mesmos bytes, o que confere de uma vez a versão, a soma de verificação e o fim do arquivo;
- os valores forem possíveis: batidas em ordem e dentro da música, andamento compatível com elas, uma janela de energia a cada 500 ms, volume e pico dentro do que a medida pode dar, e grade igual à que `buildBeatGrid` calcula agora.

Qualquer outro arquivo é ignorado, a análise é refeita e ele é substituído. Se não der para gravar, a análise vale e `cached` é `false`.

A última marca pode estar depois do último passo de 20 ms se a correção encontrar um golpe até a última amostra. O cache também aceita o último passo do modelo quando a reamostragem arredonda a duração para cima.

**Gravação.** O arquivo é escrito com nome temporário e troca de lugar com o antigo de uma vez (`AtomicTempFile::publishReplacing`), então ninguém lê um arquivo pela metade, nem de outro processo. Cancelar ou falhar apaga o temporário. O cancelamento é conferido pela última vez logo antes da troca.

**Versão.** O arquivo diz qual modelo e quais regras o fizeram:

- o modelo entra pelo SHA-256 fixado em `cmake/BeatModel.cmake`, então trocá-lo já invalida o cache. `analyzeBeats` lê o arquivo do modelo uma vez, confere esses bytes e executa os mesmos bytes, então trocar o arquivo no meio da análise não muda o resultado. Qualquer outro arquivo é recusado com `ModelUnavailable`;
- as regras de batida, grade, tom, energia, volume e harmonia são o número `DEEJAI_ANALYSIS_RULES`, em `AnalysisCache.cpp`. **Ao mudar uma regra que altera algum resultado, suba esse número.** O teste "Changing a result requires a new cache version" analisa uma música fixa e falha quando o resultado muda. Ele cobre uma música só: uma mudança que não a afeta passa sem aviso. A grade tem uma proteção a mais, porque é recalculada na leitura;
- os campos do arquivo são o `formatVersion`. Suba-o ao criar, tirar ou mudar um campo: a versão 2 trouxe o volume e o pico. A versão 3 acrescenta a harmonia. Ao abrir um projeto com cache válido da versão 2, regras 2 e o mesmo modelo, o trabalho em segundo plano relê o WAV e calcula só a harmonia. Se o conteúdo mudou entre as leituras, refaz a análise completa.

**Onde ficam o modelo e o ONNX Runtime.** O app procura `models/beat_this_final0.onnx` ao lado do próprio executável, e o build copia o modelo para lá. O vcpkg copia `onnxruntime.dll` 1.32 para a pasta de todo executável que usa a análise. A cópia ao lado do programa é a que o Windows carrega, e não a 1.17 que o Windows 11 traz em `System32`; com uma versão incompatível, a análise responde `ModelUnavailable`. O teste `app.analysis` roda só esses três arquivos fora da pasta de build, em um caminho com acento. No Linux, a biblioteca ainda vem da pasta de build.

**Erros (`AnalyzeErrorCode`):** `InvalidArgument` (caminho vazio), `FileNotFoundOrAccess` (WAV ausente ou falha de leitura do disco), `InvalidAudio` (não é um WAV do importador, está cortado ou vazio), `ModelUnavailable` e `InternalError`. Nenhuma exceção sai da função: a de um retorno de chamada vira `InternalError`. A exceção do último aviso de progresso é ignorada, porque a análise já está pronta.

**Progresso:** nunca volta para trás e só chega a 1 no sucesso.

## Análise no app (`ProjectAnalyses.h`)

`ProjectAnalyses` cuida das análises de um projeto aberto. Começa sozinha com as músicas que o projeto já tem e depois de cada importação que dá certo, guarda os resultados na memória e responde ao contrato (`readAnalysis`, em [contract/README.md](../contract/README.md#análise-das-músicas)). Ler nunca toca no disco: o hash do WAV, que diz se o cache vale, é calculado dentro do trabalho.

- **Uma por projeto:** crie depois de abrir e destrua antes de trocar de projeto e antes do `JobManager`. Destruir pede para as análises pararem, e nada delas chega ao projeto seguinte.
- **Uma análise por vez**, porque cada uma chega a cerca de 813 MB. Ela roda como trabalho `background` do `JobManager`, e as importações continuam com as duas threads delas.
- **O que toca antes é analisado antes:** chame `update(posição)` umas 4 vezes por segundo. Primeiro vêm as músicas que tocam agora e a próxima; depois o que alguém pediu, como um mashup, os stems ou uma análise; depois o resto, na ordem da fila. Se a próxima espera e a análise em andamento é de uma música mais adiante, esta para, volta à espera com o mesmo id e recomeça depois do zero. Isso só acontece quando dois `update` seguidos encontram a mesma próxima, para que mexer na fila várias vezes não jogue trabalho fora. A análise do que toca, a da próxima e a que alguém pediu nunca param por isso. Cada análise cede a vez no máximo uma vez, então mudar a próxima sem parar não impede nenhuma de terminar.
- **Prioridade baixa:** a música pode estar tocando. A thread da análise tem prioridade abaixo do normal, e as do ONNX Runtime seguem a de quem chama. No Linux isso já acontece; no Windows, `BeatAnalysis.cpp` cria essas threads para copiar a prioridade.
- **Pedir de novo a análise de uma música** cancela a anterior dela, que ninguém mais espera e que seguraria a única thread por segundos.
- **Cancelar** a qualquer momento é seguro, porque o cache só recebe arquivos inteiros.

## Som por faixa, para as barras da Sala (`Spectrum.h` e `ProjectSpectra.h`)

A Sala desenha barras que acompanham a música (RF-30): graves de um lado, agudos do outro. `prepareSpectrum` mede uma vez a força do som em cada barra ao longo da música, e a página só busca o trecho que vai desenhar. Roda em segundo plano e nunca na thread de áudio.

- **Barras:** 48, de 30 Hz a 16 kHz. As mais graves têm cerca de 20 Hz, perto do mínimo que a conta separa, e cada uma é um pouco mais larga que a anterior.
- **Passos:** 30 por segundo. O passo `n` é o som em volta do segundo `n / 30` do arquivo.
- **Janela:** 4096 amostras em 44,1 e 48 kHz, ou 85 a 93 ms, com o passo no centro. Mais curta, misturaria os graves. Mais longa, acenderia as barras antes de o bumbo soar.
- **Valor:** um byte de 0,3 dB, de −60 dB (0, silêncio) a +16,5 dB. A força de cada barra é dividida pela parte das oitavas que ela cobre. Assim, um ruído rosa, que tem a mesma energia em cada oitava como a música costuma ter, desenha uma linha reta.
- **Estéreo:** vale a média da força dos dois canais, então canais opostos não se anulam. Mono conta como dois iguais.
- **O que não entra:** volume da faixa, fades, filtros e velocidade. É a medida do arquivo, e não do que sai na caixa.

**Tamanho e cache.** São 1.440 bytes por segundo, ou 346 KB em 4 minutos. Cada música tem um arquivo `cache/espectro/<SHA-256 do original>-<taxa>.bin`. O hash é o que o projeto já guarda, então achar a medida não exige ler a música.

- O arquivo traz as regras com que foi feito e uma soma de verificação. Se estiver estragado, cortado ou for de outras regras, é medido de novo e trocado. **Ao mudar as barras, os passos ou a conta, suba `DEEJAI_SPECTRUM_RULES`**, em `Spectrum.cpp`.
- Se não der para gravar, a medida vale do mesmo jeito.
- **Trocar à mão o WAV do projeto não refaz as barras**, porque o hash é do arquivo original. Para refazer, apague `cache/espectro` e abra o projeto de novo.
- Um hash que não tenha a forma certa não vira nome de arquivo: a música é medida, e nada é guardado.

**Quando mede.** `ProjectSpectra`, dentro de `ProjectAnalyses`, cuida das medidas de um projeto aberto:

- logo depois de cada importação, sem esperar a análise, que demora bem mais;
- em um projeto que já existia, só quando alguém pede com `readSpectrum`. Medir tudo ao abrir leria cerca de 9 GB em um projeto de 100 músicas. O último pedido passa na frente do que esperava;
- uma por vez, na fila das importações, para sempre sobrar uma thread para a próxima leitura.

Se o projeto muda de pasta, ao salvar em outro lugar, a medida que espera já lê e grava na pasta certa. A que já tinha virado trabalho guardava os caminhos de antes, então é feita de novo a partir da pasta nova. As que já estavam prontas vão junto no próprio salvamento ([storage/README](../storage/README.md)).

Se a medida falha, a música toca igual e não há aviso na tela. Ela só é tentada de novo quando o projeto abre outra vez. As medidas do projeto aberto ficam na memória.

## Stems: contrato, programa, modelo, cache e trabalho (`StemSeparator.h`, `SeparatorProgram.h`, `StemModel.h`, `StemCache.h`, `ProjectStems.h`)

Separa uma música do projeto em voz, bateria, baixo e outros (RF-21). O separador de verdade fica atrás de `StemSeparator`, que não diz qual é o modelo nem onde ele roda. O app cria um `ProjectStems` por projeto, e todos usam o separador de `App::createStemSeparator()`.

**Programa à parte.** `SeparatorProgram` abre o `deejai_separator`, que o build põe ao lado do executável do app, com a licença do Demucs em `separator/LICENSE-demucs.txt`. No Windows ele precisa ficar nessa pasta, onde está a nossa `onnxruntime.dll`: em outra, o sistema daria a ele uma versão antiga.

- **Pesos:** `955717e8-8726e21a.th`, em `deejAi/models` dentro da pasta local da pessoa (`%LOCALAPPDATA%` no Windows, `~/.config` no Linux). Eles nunca vão com o app nem para o repositório ([ADR 0015](../docs/adr/0015-stems-com-demucs.md)). Sem eles, o trabalho termina com `ModelMissing`, e a pessoa lê que falta baixar o modelo.
- **Antes de começar:** `missing()` abre o programa sem argumentos, o que mostra se ele e as bibliotecas dele estão no lugar, e lê os pesos inteiros para conferir o SHA-256. Se forem outra coisa ou não puderem ser lidos (disco com defeito, falta de permissão), o app volta a oferecer o download. Ele não os apaga, porque outro app aberto pode ter acabado de pôr os certos com o mesmo nome. Qualquer outro problema (falta o programa ou uma biblioteca dele, ou outro programa segura os pesos) termina com `Unavailable` e deixa os pesos onde estão, porque baixar de novo não resolveria. Falta de memória só aparece com a separação andando.
- **Só um trecho:** com `SeparationRequest::part`, o programa recebe `--from` e `--to` e só passa pelo modelo as janelas de 7,8 s que tocam o trecho. Elas ficam nos mesmos lugares das janelas da música inteira, porque o modelo responde outra coisa quando ouve o mesmo som a partir de outro ponto. Assim, o trecho sai igual ao da música inteira, bit a bit. Cortar a música e separar o pedaço, mesmo com 7,8 s de folga, dava diferenças de até −28 dB.
- **Outra versão:** um programa anterior aos trechos recusa `--from` e `--to`. O trabalho termina com `SeparatorOtherVersion`, e a pessoa lê que precisa instalar o deejAi de novo.
- **Fim:** cancelar, trocar de projeto ou fechar o app encerra o programa sem pedir, e a espera por esse fim é de no máximo 3 s. Se o app morrer, o sistema encerra o programa: Job Object no Windows, sinal de morte do pai no Linux.
- **Memória no Linux:** o sistema pode matar o programa sem que ele diga nada. Esse fim conta como `NoMemory`.

**Modelo.** `StemModel` guarda o aceite do aviso de uso pessoal e baixa os pesos, uma vez por computador. Quem baixa é o Node que vai com o app, com `download.mjs`, porque o JUCE não tem HTTPS no Linux. O build põe esse script em `separator/`, na pasta do app. Ele exige HTTPS com certificado válido e não segue desvio para outro endereço. Só os testes usam `http`, e só em 127.0.0.1.

- O arquivo chega com nome provisório e só vira o modelo depois de conferidos o tamanho e o SHA-256. Cancelar, falhar ou fechar o app apaga o provisório, e o que sobrar de uma queda sai no próximo download. O app não espera o disco confirmar a gravação, porque um disco ocupado seguraria quem cancela ou fecha o app. Se faltar luz e o arquivo se estragar, a conferência antes da separação percebe.
- O download é `lengthy`, como as separações, então no mesmo app os dois se revezam. Com dois apps abertos, os dois podem baixar, e os dois terminam com o modelo certo.
- `status()` só olha o tamanho do arquivo, porque responde na hora à página. Se a conferência antes de uma separação não conseguir ler os pesos ou achar outra coisa neles, eles contam como faltando até um download terminar bem ou o app fechar. O download tenta lê-los de novo antes de ir à internet e só os troca depois de conferir os novos.
- O Node do download não recebe a `NODE_OPTIONS` da pessoa, que poderia impedir que ele abrisse.

**Cache.** `prepareStems` guarda cada música em `stems/<SHA-256 do WAV>/`, com `vocals.flac`, `drums.flac`, `bass.flac`, `other.flac` (16 bits) e `manifest.json`. Tudo é feito em uma pasta temporária, que muda de nome quando está pronta. Cancelar, falhar ou fechar o app apaga a pasta temporária, e o que sobrar de uma queda sai no próximo pedido.

- O manifesto traz a música, o modelo com a versão, as regras, o formato do áudio e o tamanho e a soma de cada arquivo. Qualquer diferença do esperado refaz a música. O que estava lá só sai quando há algo para pôr no lugar.
- **Ao mudar algo aqui que altera o som, suba `kRules`**, em `StemCache.cpp`. O que muda no separador sobe a versão dele.
- Se a pasta antiga estiver em uso ou presa por outro programa, a nova ganha um número no fim do nome.
- **Trecho (`part`):** fica em `stems/<SHA-256 do WAV>-<início>-<fim>/`, em amostras da música, e o manifesto repete os dois números. Quem pede um trecho recebe a música inteira, se ela está pronta, ou um trecho que contenha o pedido. Um trecho nunca serve quem pede a música inteira, e outro trecho da mesma música é separado à parte. Cada um conta como um item do limite e sai sozinho. Quando a música inteira fica pronta, os trechos dela que ninguém usa saem. O contrário não vale: um trecho pronto nunca tira a música inteira, mesmo estragada ou de outra versão do modelo. Ela sai pelo limite ou quando alguém pede a inteira.
- **Arquivos da pessoa:** ela pode guardar coisas em `stems/`. O cache só apaga uma pasta que tenha um nome que ele dá, lido por `core/StemsFolder.h`, e só os arquivos que ele grava. Com qualquer outra coisa dentro, a pasta fica e não conta no limite.
- Em uso, limite e último uso seguem as regras do [cache de velocidade](#cache-das-músicas-em-outra-velocidade-stretchcacheh), com a mesma implementação (`CacheFiles.h`).

**Taxa e alinhamento.** O separador só vê a taxa que ele declara. O cache converte a música antes e os stems depois, com o `decodeToWav`, e confere taxa, canais e tamanho do que recebeu. Um stem com tamanho errado ou com amostra que não é número falha, em vez de ser completado. Um trecho vai ao separador com cerca de 25 ms a mais de cada lado, a partir de um instante que tem amostra nas duas taxas. Sem isso, o filtro da volta daria amostras diferentes das da música inteira.

**Pico absurdo.** Uma amostra acima de 16 vezes o máximo (24 dB) também é falha da separação, e nada é guardado. Como os quatro stems baixam juntos, ela deixaria todos quase mudos, e o que se perde em 16 bits não volta com o volume. Até esse limite, o ruído dos 16 bits fica pelo menos 72 dB abaixo do máximo. Stems de verdade passam do máximo por poucos dB.

**Volume (`gainDb`).** Um stem pode passar do máximo de 16 bits mesmo quando a música não passa. Aí os quatro baixam juntos e `gainDb` diz quanto. Quem tocar precisa devolver esse volume. Um trecho tem o ganho dele, que pode ser outro.

**Espaço.** O disco precisa ter lugar para cinco cópias da música sem compressão, cerca de 460 MB em 4 minutos estéreo a 48 kHz. Um trecho precisa de duas cópias, ou de uma e dos quatro stems dele, o que for maior. Isso é conferido antes de separar, e depois de `StemSeparator::missing()`, para nenhuma música sair por uma separação que nem começaria. Se faltar, saem os stems usados há mais tempo, só os necessários. Ficam os que estão em uso e os que servem a este pedido ou aos que esperam a vez no projeto (`waitingSongs`), que o limite de tamanho também respeita. Se nem assim couber, nada é apagado e o erro é `WriteFailed`. As músicas que esperam são lidas inteiras, o que demora, então a trava do cache fica solta nessa hora. Antes de apagar, a lista é pedida de novo com a trava na mão. Se alguém pediu outra música nesse meio tempo, ela também é lida e a conta recomeça.

**Trabalho.** `ProjectStems` cuida de um projeto aberto. Pedir de novo uma música que já está a caminho devolve o mesmo trabalho. A música inteira e cada trecho dela são trabalhos diferentes. Eles são `lengthy` no `JobManager`: um por vez, em uma thread de prioridade baixa só deles. Com outra separação em andamento, o pedido primeiro procura a música no cache, na fila `background` (`onlyReady`), para o que está pronto não esperar minutos. Se não está, o mesmo trabalho entra na fila demorada. O que ficou pronto é segurado enquanto o projeto está aberto, então o limite de 5 GB só vale de fato na primeira separação depois de reabrir.

O mesmo trabalho mede o volume da voz sozinha (`CachedStems::vocals`), porque é com a voz separada que se sabe onde alguém canta. São as janelas de meio segundo da análise da música, com o volume que o cache tirou (`gainDb`) devolvido antes, então o mesmo segundo dá o mesmo valor no trecho e na música inteira. Se a medida falhar, a lista fica vazia, e a separação vale do mesmo jeito.

## Mashup: som e trabalho (`Mashup.h`, `MashupJob.h`)

`renderMashup` grava um WAV com a voz de uma música sobre a base de outra (RF-40, [ADR 0016](../docs/adr/0016-musica-com-partes-separadas.md)). Os trechos, a velocidade e o tom vêm de `mix/` (`MashupSuggestions.h`); aqui nada é escolhido. Roda em segundo plano e nunca na thread de áudio.

- **Stems:** podem ser da música inteira ou só do que toca, e o mashup sai igual. Só o arredondamento dos stems para 16 bits pode mudar, quando um deles teve de baixar de volume e o outro não. Quem separa só o que toca pede `withVoiceMargin()` da voz e o trecho exato da base. Se faltar algo do que é lido, falha com `InvalidArgument`.
- **Voz:** sai do cache de stems, recebe de volta o volume que ele tirou (`gainDb`) e passa pelo `stretchWav` com 0,25 s a mais de cada lado, para o esticador não ter bordas dentro do trecho. O volume volta antes de qualquer medida, porque o `gainDb` depende de tudo o que foi separado junto. Sem isso, a voz mudaria de volume conforme o cache tem o trecho ou a música inteira.
- **Base:** é o WAV da música menos a voz, com o volume do cache (`gainDb`) devolvido antes da conta. As outras três partes não são lidas.
- **Volume:** a voz fica com o mesmo volume percebido (LUFS) da base, mas sobe no máximo 12 dB acima do que tem na música dela. Se a soma passar do máximo, voz e base baixam juntas, com um ganho só. Quem passa `volumes` escolhe quantos dB cada parte fica mais alta do que na música dela, e o arquivo sai exatamente assim, mesmo com a soma acima do máximo. É o que a Sala faz no mashup que liga duas músicas, com o volume em que cada uma toca. `MashupInfo` diz quanto cada parte mudou no fim.
- **Bordas do mashup comum:** 5 ms de fade no começo e no fim para preservar a primeira batida.
- **Ponte entre X e Y (#592):** a voz de X na entrada e a base de Y na saída mantêm os 5 ms que se completam com o fade da vizinha na Sala. Só a base que entra e a voz que sai podem ganhar uma rampa de 20 ms dentro do WAV. Em cada ponta, se os 15 ms da borda têm pelo menos quatro vezes a energia dos 15 ms ao lado, ficam os 5 ms para preservar o ataque. Nada muda de posição ou de duração.
- **Limites da ponte:** a energia local não identifica frases nem todos os ataques. A rampa fica gravada mesmo se as vizinhas mudarem. Entrar no meio do arquivo não refaz a rampa. Ainda é preciso ouvir as emendas com voz cantada, bateria forte e mudanças de tom e velocidade. Uma troca mais longa entre os clipes exigiria rever o [ADR 0016](../docs/adr/0016-musica-com-partes-separadas.md).
- **Título:** “Voz de X com a base de Y”, em UTF-8, depois do áudio (`LIST/INFO`). O importador o lê. Outros programas podem mostrar os acentos errados.
- **Trecho sem voz ou sem base:** falha com `SilentVoice` ou `SilentBacking`. Só conta como silêncio o que não passa de −70 LUFS, então um resto de instrumento na voz separada ainda conta como voz.
- **Disco:** a voz das duas músicas vira WAV em uma pasta temporária ao lado da saída. São cerca de 10 MB por música com os stems só do que toca, e 92 MB com os de uma música inteira de 4 minutos em estéreo. A pasta some no fim, no cancelamento e no erro, mas não se o app cair no meio (ver **Trabalho**).
- **Limite das batidas:** a voz segue a base a menos de 1 ms a partir dos cortes pedidos. Se os cortes caem na batida depende da análise ([Batidas no lugar do som](#batidas-no-lugar-do-som-beatattacksh)).

**Trabalho.** `prepareMashupJob` monta o WAV em `cache/mashup/`, dentro do projeto, e o importa como qualquer música, tudo no mesmo trabalho do `JobManager`. Assim, o que chega à fila é um arquivo comum em `media/`, que não depende mais das duas músicas. O trabalho é `background`. Quem não pode esperar as análises o marca também como `urgent`, como a Sala faz com o mashup que liga a música que toca à seguinte.

- A receita (`MashupRecipe`) entra no projeto com a mídia, no mesmo comando, e diz com que volume cada parte ficou.
- O arquivo de trabalho é apagado em qualquer fim. O que sobrar de uma queda sai quando o projeto abre (`removeUnfinishedMashups`).
- `InvalidTarget` diz que o mesmo par daria no mesmo, porque o trecho não tem voz ou não tem base. Nos outros erros vale tentar de novo.
- Quem mostra os pares, escolhe os trechos, pede as separações e diz o lugar do mashup na fila é a Sala (`room/Mashups.h`). Ela pede só o que toca de cada música, para a pessoa não esperar a separação das duas inteiras. Para ligar duas vizinhas, pede da voz um pedaço maior, no fim da primeira, porque ainda não sabe onde alguém canta.

## Decisões técnicas

### Segurança para arquivos não confiáveis
- O arquivo de origem é aberto diretamente pelo sistema operacional (`CreateFileW` no Windows com prefixo `\\?\`, `open(..., O_RDONLY | O_NONBLOCK | O_CLOEXEC)` + `S_ISREG` no Linux) e entregue ao FFmpeg por um `AVIOContext` próprio (`AVFMT_FLAG_CUSTOM_IO`), passando `nullptr` como URL.
- Defesa em três camadas contra abertura de arquivos ou endereços secundários:
  1. Sondagem prévia (`av_probe_input_buffer2`) no nosso `AVIOContext` **antes** de `avformat_open_input`, recusando demuxers de lista, contexto filho, rede, sequência de imagens ou texto/legenda (`concat`, `hls`, `applehttp`, `dash`, `imf`, `vobsub`, `sap`, `rdt`, `sdp`, `rtp`, `rtsp`, `dvdvideo`, `image2`, `image2pipe`, `mlv`, `tty`, `ffmetadata`, legendas etc.) antes que qualquer `read_header` possa executar; só o `AVInputFormat` aprovado é entregue a `avformat_open_input`.
  2. `protocol_whitelist = "none"` no `AVFormatContext` e no `AVIOContext`, propagada pelo FFmpeg (`ff_copy_whiteblacklists`) a quaisquer contextos filhos, impedindo o uso de qualquer protocolo (inclusive `file`).
  3. `formatCtx->io_open` recusando com `AVERROR(EPERM)`, `enable_drefs=0`, `safe=1` e FFmpeg compilado com `--disable-network` e `--disable-avdevice`.
- Todos os callbacks C entregues ao FFmpeg (`read`, `seek`, `interrupt`, `io_open`) são `noexcept`: qualquer exceção lançada por `isCancelled` é capturada no callback em `std::exception_ptr`, aborta o FFmpeg com código de erro e é relançada com segurança já em código C++ (com limpeza RAII garantida).
- Limites explícitos impedem travamento e explosão de memória ou disco: `probesize = 4 MiB`, `max_analyze_duration = 5 s`, `max_probe_packets = 2500`, orçamento máximo de leitura de `max(64 MiB, 16 * tamanho_do_arquivo)` no `AVIOContext`, limite de `1024` pacotes ruins consecutivos e `100000` pacotes ruins totais, silêncio por pacote ruim limitado a `2 s`, silêncio total por dano limitado a `clamp(25% da duração conhecida, 2 s, 60 s)` (ou `10 s` quando a duração é desconhecida — ao exceder, para e marca `truncated = true`), limite separado para pausas legítimas de `PTS` em contêineres esparsos (`min(duração declarada + 1 s, 600 s)`, ou `600 s` sem duração conhecida, e teto de `256 MiB` — ao exceder, recusa com `CorruptedData` o arquivo que declara a duração e, no que não declara, importa até a pausa com `truncated = true`), canais limitados a `1..64` e taxa de origem a `1000..768000 Hz`.
- Fluxos não escolhidos (vídeo, legendas, outras faixas) recebem `discard = AVDISCARD_ALL` após `avformat_find_stream_info`, evitando ler a carga de vídeo em arquivos grandes.
- O log do FFmpeg é silenciado uma única vez via `std::call_once` (`av_log_set_level(AV_LOG_QUIET)` + callback vazio), seguro para chamadas concorrentes em múltiplas threads.

### Fronteira entre aviso e erro em arquivos corrompidos ou truncados
- **Erro (`CorruptedData`):** arquivo vazio (0 bytes), falha ao abrir/sondar um contêiner cuja assinatura mágica é reconhecida, deslocamento inicial áudio/vídeo fora do limite de segurança, ou fluxo em que **nenhum** quadro de áudio válido pôde ser decodificado.
- **Sucesso com aviso (`Ok`, `warningCount > 0`):** quando pelo menos um quadro válido foi decodificado:
  - Pacote isolado corrompido (`avcodec_send_packet` / `avcodec_receive_frame` retorna erro ou `AV_PKT_FLAG_CORRUPT` sem quadros) incrementa `warningCount`. Quando ocorre no início do fluxo (antes do primeiro quadro bom), o silêncio inicial é preenchido pelo `PTS` confiável do primeiro quadro ou pela estimativa acumulada dentro do orçamento de dano (sem dobrar o deslocamento de vídeo quando houver vídeo, e sem afetar o atraso normal de preparo de MP3/AAC quando não houver perda). No meio do fluxo, quando o próximo quadro válido chega com `PTS` confiável (como os índices exatos de amostra nos cabeçalhos de quadro do FLAC), o intervalo perdido é preenchido com a quantidade exata de silêncio pelo `PTS`, mantendo o restante do áudio na batida; sem `PTS` de avanço, usa a duração estimada dos pacotes perdidos (limitada a `2 s` por pacote e ao teto total de silêncio por dano).
  - Em contêineres que admitem linha do tempo esparsa (como Matroska, MP4 e Ogg), o `PTS` é só aproximado: o relógio deriva, cada tempo oscila e um deles pode estar errado. Por isso, `ContainerClock` não decide olhando um quadro só. Ele compara o `PTS` com o fim do áudio já escrito e trata a diferença assim:
    - **Pausa ou pacote perdido:** vira silêncio quando o quadro salta mais de **10 ms**, a diferença passa de **50 ms** (acima da oscilação normal, de até ±20 ms) e os quadros seguintes confirmam. Para isso, até **7 quadros** esperam na memória. Um tempo errado isolado é ignorado, inclusive no primeiro quadro de um vídeo e logo depois de uma pausa.
    - **Deriva:** não é silêncio. A referência acompanha o relógio a no máximo 0,12% e só anda quando os últimos 16 quadros estão todos do mesmo lado dela. Assim, a pausa depois de minutos de deriva mantém o próprio tamanho, e o erro não se soma de uma pausa para outra.
    - **Perdas pequenas:** um salto que ainda não chega a 50 ms fica anotado, para não ser confundido com deriva, e é preenchido quando a soma passar do limite. A anotação perde 1 ms a cada 5 s e some quando os tempos voltam para perto da referência: pacote perdido não volta, tempo atrasado volta. No preenchimento, a parte que tinha virado deriva é devolvida, até 50 ms.
    - **O que ainda erra:** perdas de pacotes curtos escondidas na oscilação só são notadas quando se somam. Com um pacote de 20 ms perdido a cada 2 s e oscilação de 16 ms, o teste mede 17 ms de erro, e o pior caso em simulação numérica foi cerca de 70 ms. Com oscilação mais forte ou deriva junto, a simulação chegou a cerca de 200 ms, e a cerca de 460 ms em uma hora com um pacote perdido por minuto. O contrário também pode acontecer: um relógio adiantado cujos tempos ainda ficam segundos fora do lugar e voltam pode abrir um buraco. Na simulação, isso ocorreu em 12 de 600 gravações sorteadas, todas com deriva de 0,013% ou mais; sem deriva, em nenhuma.
    - O silêncio de pausa não consome o orçamento de dano nem marca `truncated`; ele tem o limite próprio contra `PTS` hostil. A mesma referência calcula o silêncio de dano. Quando um dano ocorre junto a uma pausa, só a parte estimada como perdida entra no orçamento de dano, e o restante (ou o intervalo inteiro, sem estimativa) usa o de pausa. Se passar do teto, trunca com aviso e preserva o áudio já decodificado.
    - Em fluxos elementares contínuos (`flac`, `wav`, `aiff`, `mp3`, `aac`), o `PTS` é contado por amostra e não oscila. Nenhum quadro espera, e a comparação continua quadro a quadro (`> 5 ms` indica quadros pulados pelo parser, com aviso e orçamento de dano).
  - Arquivo truncado (erro de leitura após quadros válidos, dano no fim do arquivo sem quadro seguinte, teto de silêncio por dano atingido, fim prematuro em contêineres de duração exata como WAV, FLAC e AIFF com perda superior a `max(2048 amostras, 50 ms)`, tamanho real menor que o declarado no cabeçalho RIFF/RF64/AIFF, ou tamanho real menor que o total de bytes declarado no cabeçalho Xing/Info de MP3) é importado até o ponto legível com `truncated = true` e `warningCount > 0`.

### Exatidão temporal, canais e formato de saída
- **Preparo e enchimento (MP3 e AAC):** `codecCtx->pkt_timebase` é configurado com `audioStream->time_base` e `AV_CODEC_FLAG2_SKIP_MANUAL` permanece desligado, para o `libavcodec` descartar automaticamente `AV_PKT_DATA_SKIP_SAMPLES` (encoder delay e trailing padding). Ao final do fluxo, tanto o decodificador quanto o `SwrContext` são drenados completamente antes de verificar se houve amostras gravadas (incluindo entradas muito curtas que ficam retidas no filtro inicial do `libswresample`).
- **Áudio de vídeo começando após o tempo zero:** quando existe uma faixa de vídeo real (ignorando capas embutidas com `AV_DISPOSITION_ATTACHED_PIC`) e o primeiro quadro de áudio decodificado tem `PTS` posterior ao início do vídeo, a diferença positiva é preenchida com silêncio no início do WAV para preservar a posição relativa ao vídeo. Por segurança contra cabeçalhos maliciosos, deslocamentos acima de `60 s` ou além do fim da duração declarada do vídeo (+1 s de folga) são recusados com `CorruptedData`. Se o áudio começar antes ou junto do vídeo (ou em arquivos só de áudio), nenhum silêncio inicial é inserido.
- **Canais e mudanças no meio do fluxo:** mono permanece mono, estéreo permanece estéreo e mais de 2 canais (ex.: 5.1) são convertidos para estéreo pela matriz padrão do `libswresample` com `rematrix_maxval = 1.0`, garantindo que a soma de ganhos por canal de saída nunca ultrapasse `1.0` (0 dBFS quando a origem não ultrapassa 0 dBFS). Mudanças de taxa, formato de amostra ou layout de canais no meio do fluxo drenam o reamostrador atual e recriam o `SwrContext` sem falhar.
- **WAV float 32 bits, RF64 e publicação atômica:** grava em fluxo com buffer de 64 KiB em um arquivo temporário exclusivo (`CREATE_NEW` / `O_EXCL`) na mesma pasta do destino, reservando um bloco `JUNK` de 36 bytes logo após `WAVE`. Ao finalizar, se o tamanho exceder 4 GiB (`0xFFFFFFFF` bytes), promove o cabeçalho no lugar para **RF64** (`RF64` + `ds64`, EBU Tech 3306), legível pelo `WavAudioFormat` do JUCE. A montagem do `DecodedMediaInfo` e a notificação final de progresso `1.0` acontecem **antes** da publicação atômica (`MoveFileExW` sem `MOVEFILE_REPLACE_EXISTING` no Windows; `link()` + `unlink()` com fallback `renameat2(..., RENAME_NOREPLACE)` no Linux), de modo que nada pode lançar depois da troca e qualquer erro, cancelamento ou exceção remove apenas o temporário criado pela própria chamada sem deixar saída publicada.
- **Quem espera o disco:** o `WavWriter` só termina quando o disco confirma a gravação, a não ser que quem chama peça o contrário (`rebuildable`). Esperam o WAV importado e o mashup pronto, que a pessoa perderia em uma queda de luz. Não esperam os temporários da separação e do mashup, que o app apaga em seguida, nem o que o app refaz sozinho: os stems, as músicas em outra velocidade, as análises e os espectros. Nesses caches, um arquivo estragado pela queda é percebido na conferência antes do uso.
- **SHA-256 da origem:** calculado sobre o **mesmo descritor de arquivo aberto** usado na decodificação (via `AVSHA` do `libavutil`), evitando divergência se o caminho mudar durante a importação.

## Mudar a velocidade e o tom (`TimeStretch.h`)

Prepara uma música antes de tocar (RF-17, [ADR 0004](../docs/adr/0004-time-stretch-pre-renderizado.md)): `stretchWav(const StretchOptions &options)` lê o WAV que `decodeToWav` gravou, muda a velocidade por uma razão constante, e o tom só se for pedido, e grava outro WAV, que o motor toca como áudio comum. Roda em segundo plano e nunca na thread de áudio.

- **Razão:** `speedRatioForBpm(origem, destino)` dá a razão entre dois BPMs. A faixa aceita vai de 2/3 a 3/2, porque quaisquer duas músicas ficam a no máximo 1,41 uma da outra quando metade e dobro contam como iguais. Fora dela o erro é `RatioOutOfRange`: quase sempre é um BPM detectado pela metade ou pelo dobro. Razão 1 sem mudar o tom copia as amostras.
- **Tom:** `pitchSemitones` vai de -2 a +2, em semitons inteiros. Fora disso o erro é `PitchOutOfRange`. A música é esticada por `razão / 2^(tom / 12)` e reamostrada por `2^(tom / 12)` (`Resampler.h`), porque o transpositor da biblioteca desafina o grave (nota no ADR 0004). Duração e batidas ficam onde ficariam sem mudar o tom.
- **Filtro do tom:** ao subir o tom, o que passaria da metade da taxa é cortado, para não voltar como outra nota. A +2 semitons e 48 kHz, fica o que está até cerca de 18,9 kHz na origem, que soa a 21 kHz.
- **Posição e duração:** a amostra `n` da origem fica em `n / razão` na saída, a menos de 1 ms. Com o tom 2 semitons acima ou abaixo, pode chegar a 1,2 ms em velocidades extremas (perto de 0,67 com +2 e de 1,26 a 1,34 com -2), longe do que a mixagem automática usa (0,94 a 1,06). A saída tem exatamente `stretchedLength(amostras, razão)` amostras.
- **Latência:** o Signalsmith Stretch precisa de áudio adiante do ponto que devolve. A música entra adiantada nessa medida, calculada sempre desde o início, então o arredondamento não se acumula.
- **Começo:** 0,24 s de silêncio entram antes da música, e o que sai deles é descartado. O caminho pronto da biblioteca (`exact()`) dobra o volume de uma música que já começa alta.
- **Blocos:** o esticador anda sempre 30 ms por vez, e a leitura do disco é separada disso. O resultado não depende do tamanho da leitura, e a memória não cresce com a música: cerca de 1 MB, com limite de 8 MB no teste.
- **Origem aceita:** WAV ou RF64 float de 32 bits, mono ou estéreo, na taxa do projeto. Outra taxa é recusada com `SampleRateMismatch`, porque a importação já converte. Origem sem áudio, ou em que a leitura termina antes do áudio declarado, é recusada com `CorruptedData`.
- **Amostras estragadas:** viram silêncio no `WavReader`, pela mesma regra da análise. Uma só estragaria o resto da música dentro do esticador.
- **Gravação:** igual à da importação, com arquivo temporário exclusivo e troca atômica. Não sobrescreve nada, e cancelar ou falhar não deixa restos. O cancelamento é consultado a cada 30 ms de áudio; só a descarga final para o disco não pode ser interrompida.
- **Signalsmith sem o Tracktion:** o alvo `deejai_signalsmith` expõe só os cabeçalhos da biblioteca. `TimeStretch.cpp` é o único arquivo que os inclui e troca o nome do namespace, para que o ligador não misture a nossa compilação com a do Tracktion.

`stretchWav` sozinho não percebe se outro programa mudar a origem durante a leitura. Quem confere isso é o cache, abaixo.

## Cache das músicas em outra velocidade (`StretchCache.h`)

`prepareStretchedWav` recebe uma música importada, uma velocidade, um tom, uma pasta e um limite de tamanho, e devolve o caminho de um WAV pronto para tocar. Se ele já existe e está inteiro, nada é esticado de novo. Uma música estéreo de 4 minutos ocupa cerca de 92 MB. Roda em segundo plano e nunca na thread de áudio. Com velocidade 1 e sem mudar o tom, toque o próprio original.

A pasta deve ser só deste cache. Ela pode ser apagada a qualquer momento: o que faltar é refeito.

**Nome do arquivo:** `deejai-stretch-<chave>-<soma>.wav`.

- A chave junta o hash do conteúdo do WAV importado, a velocidade, a taxa e a versão do esticador ([ADR 0009](../docs/adr/0009-transicao-entre-musicas.md)). O tom entra só quando é diferente de 0: assim, o que foi preparado antes de ele existir continua valendo. O volume das partes também só entra quando muda alguma coisa. O caminho da música não conta. O hash é do WAV, e não o do arquivo original que está no projeto, porque é o WAV que é lido.
- A soma é o hash do próprio arquivo. No nome, ela aparece junto com ele, na mesma troca atômica, e não há índice que possa ficar desatualizado.
- A versão é a da biblioteca mais o número `kRules`, em `TimeStretch.cpp`. **Ao mudar algo que altera o som, suba esse número.** Nenhum teste avisa se isso for esquecido.

**Volume de cada parte** (`stemLevels`, [ADR 0016](../docs/adr/0016-musica-com-partes-separadas.md)). A conta parte do original e soma só o que muda, antes de esticar, enquanto a música é lida (`StemMix.h`):

- “Outros” é o original menos voz, bateria e baixo. O `other.flac` do cache de partes nunca é lido.
- Onde tudo está a 0 dB, as amostras são as do original, bit a bit. Se for assim na música inteira, o arquivo é o comum.
- Basta ter as partes do trecho que muda. Sem elas o erro é `StemsMissing`, e `StemsUnreadable` se estiverem estragadas ou forem de outra música.
- As partes necessárias viram WAVs temporários na mesma pasta durante o preparo: até três, de cerca de 92 MB cada em 4 minutos.
- A chave leva os volumes, e não a versão do separador. Assim, o que está pronto é achado mesmo sem `stems/`. Em troca, um separador melhor não refaz o que já existe.
- **Ao mudar a conta, suba `kRules`**, em `StemMix.cpp`.

**Conferência completa a cada uso.** A música e o arquivo pronto são lidos inteiros, em blocos. O hash é o MurmurHash3 de 128 bits, que já vem no FFmpeg e é mais de dez vezes mais rápido que o SHA-256. Ele protege contra acidente, e não contra alguém que monte dois arquivos com o mesmo hash. Um arquivo estragado é apagado e refeito. Se ele estiver em uso ou preso por outro programa, fica onde está, e o novo ganha um número no fim do nome.

**A origem não pode mudar no meio.** O hash é calculado antes e de novo sobre os mesmos bytes que são esticados. Se os dois diferem, nada é guardado e o erro é `SourceChanged`.

**Em uso.** O resultado traz um `shared_ptr`. Enquanto existir uma cópia dele, nenhuma chamada deste processo apaga ou muda o arquivo. Entregue uma cópia ao motor em `inUse`: ele a guarda até fechar o arquivo, também com o som tocando ([audio/README](../audio/README.md#músicas-em-outra-velocidade)). Nunca solte a última na thread de áudio.

**Limite.** Quem chama escolhe; o do app está em [Preparo](#preparo-das-músicas-em-outra-velocidade-projectstretchesh). Depois de cada preparo que dá certo, saem primeiro os arquivos usados há mais tempo. Cancelar ou falhar não apaga nenhuma música pronta. Por isso a pasta pode passar do limite durante o preparo, em uma música para cada chamada em andamento. `cacheBytes` diz o tamanho final. Ele passa do limite quando o que está em uso não cabe, ou quando o Windows não deixa apagar um arquivo aberto por outro programa, que é tentado de novo na próxima vez.

**Último uso.** Nós mesmos gravamos a data de acesso do arquivo ao preparar e ao soltar, sem depender do sistema, que muitas vezes não a atualiza. No preparo ela é gravada depois de conferir o arquivo, porque a leitura pode trocar a nossa hora pela do relógio do sistema, que é menos preciso e fica até alguns milissegundos atrás. A data de modificação não muda, porque o Tracktion recarrega um arquivo quando ela muda. Se a data de acesso não puder ser gravada, o preparo continua valendo: o arquivo só parece usado há mais tempo do que foi, no pior caso desde que foi criado, e pode sair antes de outros.

**Restos de uma queda.** Cada chamada avisa ao sistema que está usando a pasta, e o sistema esquece o aviso se o processo morrer. Quem chega e não encontra ninguém apaga os temporários que houver.

**Arquivos de outros** na pasta ficam como estão e não contam no limite.

## Preparo das músicas em outra velocidade (`ProjectStretches.h`)

`ProjectStretches` cuida das músicas em outra velocidade de um projeto aberto. Ele lê no projeto quais músicas e velocidades os clipes têm, prepara as que tocam antes e segura os arquivos até elas serem ouvidas. Não escolhe músicas nem velocidades: isso é de `mix/`. No app, `App` o liga ao motor: `find` responde ao `FindStretched`, e `onChange` chama `PlaybackSession::stretchedChanged`.

**Como usar.** Crie um por projeto, depois de abrir. Destrua antes de trocar de projeto e antes do `JobManager`, mas depois do motor que usa `find`. O destrutor pede para os preparos pararem e não espera por eles.

- `update(posição)` decide tudo. Chame umas 4 vezes por segundo, com o som tocando ou parado, com a próxima amostra a ser ouvida. O projeto só é copiado quando a revisão dele muda.
- `find(mídia, velocidade)` responde de memória, com o arquivo pronto ou nada.
- `onChange` avisa que `find` tem respostas novas, para o motor receber o mesmo projeto de novo. Vem no máximo uma vez por `update`, juntando tudo o que ficou pronto, porque abrir cada arquivo ocupa a thread de mensagens.

**O que fica seguro, nesta ordem:** o que está tocando, as duas próximas e as seguintes, enquanto couberem no limite. A mesma música na mesma velocidade conta uma vez, mesmo em vários clipes. Ela conta como ouvida depois da última amostra do último clipe. Aí o arquivo é solto, mas continua no cache até faltar espaço. Se a posição volta, ele é conferido ou refeito, e o clipe fica em silêncio até lá.

**Limite de 2 GB** (`kStretchCacheLimit`). Uma música estéreo de 4 minutos ocupa 48.000 × 240 × 8 bytes = 92 MB. Cabem cerca de 21, ou 1 h 25 de música. O mínimo em uso é de cerca de 0,4 GB: duas soando juntas em uma transição e as duas próximas. Sem limite, seriam cerca de 1,4 GB por hora. A conta supõe que toda música é estéreo, então as mono ocupam metade do previsto. Se só o que toca e as duas próximas já passarem do limite, elas ficam assim mesmo, e nada além delas é preparado. A pasta também pode passar do limite em uma música durante um preparo, ou até o preparo seguinte, quando o motor ainda não fechou um arquivo.

**Quando um preparo começa e para:**

- Uma velocidade só é preparada quando dois `update` seguidos a encontram no projeto. Assim, arrastar a velocidade não começa um preparo por movimento.
- O preparo que não serve mais a nenhum clipe a ser ouvido é cancelado e não deixa restos. O que já está em andamento e ainda serve termina, mesmo que outras músicas passem à frente. A exceção é a próxima troca: se as duas vagas estão com músicas mais adiante, a mais distante para e recomeça depois. Cada arquivo para no máximo uma vez até ficar pronto.
- Enquanto há música da fila sendo lida ou analisada, e por mais 2 s, só o que toca e as duas próximas começam a ser preparadas. A ordem e as velocidades das outras ainda podem mudar.
- Ao mudar a fila, a Sala remonta a mixagem em partes, e uma velocidade pode sair do projeto e voltar. Um arquivo pronto continua seguro por 2 s, se couber no limite junto com os outros.
- Pedir uma música que já está na fila ou em andamento devolve o mesmo trabalho, sem recomeçar.
- A música que falhou, ou que alguém cancelou, só é tentada de novo a pedido (`stretch_media`, no [contrato](../contract/README.md#músicas-em-outra-velocidade)), quando sai do projeto e volta, ou ao reabrir.
- Um arquivo apagado por fora é refeito sozinho. Cada `update` confere um dos arquivos seguros. Um arquivo que foi alterado, e não apagado, só é percebido no próximo preparo.

**Fila própria.** Os preparos são trabalhos `urgent` do `JobManager`: rodam no máximo dois ao mesmo tempo, em duas threads de prioridade baixa só deles, e não esperam as análises. Quando a ordem muda, `runFirst` reordena os que esperam sem trocar o id.
