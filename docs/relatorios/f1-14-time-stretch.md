# Teste de risco do time-stretch no Tracktion Engine (F1-14)

Feito em 2026-12-19, sobre o commit `4490a02` da `main` (Tracktion Engine fixado em `7fc40718905c2e98804584831725cb39810681e5` com o patch `0001`), cobrindo **RF-17** (ajustar o tempo de um clipe ao BPM do projeto sem mudar o tom) e **RNF-03** (32 faixas com 4 efeitos sem falhas de áudio).

## Resposta curta

**O time-stretch de dentro do Tracktion não serve. Esticar o áudio nós mesmos, antes de tocar, resolve a sincronia e os buracos** e mantém o Tracktion como motor: veja [a medição](#pré-renderização-feita-por-nós-medida-depois-por-claude) e o [ADR 0004](../adr/0004-time-stretch-pre-renderizado.md), aceito pelo dono do projeto em 19/12/2026.

Ficam dois pontos pendentes, os dois com saída conhecida e ainda não construída:
- **Estalo quando a reprodução salta** (volta do loop da região ou pulo). Acontece também sem esticar nada, porque é do transporte do Tracktion. Está na issue #57.
- **Queda curta, de 1,25 ms, na emenda de um trecho esticado em loop** em alguns BPMs. É do nosso crossfade, para a fase 3A.

As medições de alinhamento foram refeitas em 2026-12-20. A primeira régua misturava as duas músicas e aprovava até uma batida apagada. A atual mede uma música por canal e é testada com defeitos plantados. A revisão do Codex ainda achou dois furos nela: 0,1 s perto do começo não era conferido, e uma captura quase toda muda era aprovada. Os dois foram fechados, tudo foi medido de novo e nenhum número de alinhamento, buraco ou estalo mudou.

O que segue é o resultado do time-stretch de dentro do Tracktion. **Não serve como está hoje** — nem com SoundTouch, nem com Signalsmith, nem no modo pré-renderizado (proxy), nem em tempo real, com ou sem os commits de time-stretch já presentes no ramo `feature/v3.6` do Tracktion. **Nenhuma das 8 combinações medidas passou nos critérios mínimos para emendas**, o que aciona a cláusula de reabertura do [ADR 0003](../adr/0003-tracktion-engine.md) e devolve a decisão do motor para o dono do projeto.

O motivo não é a qualidade matemática da biblioteca de esticamento (o Signalsmith sozinho mantém estabilidade interna abaixo de 1 ms e preserva o tom exato), e sim **defeitos de integração dentro do próprio Tracktion Engine**:

1. **Em tempo real (`WaveNodeRealTime`):** falha em **alinhamento** (desalinhamento variável de 9,4 a 9,5 ms no SoundTouch e 29,4–30,0 ms no Signalsmith, com batidas perdidas na volta do loop e ao pular de posição), em **alocações/esperas na thread de áudio** (SoundTouch aloca memória em 100% das rodadas de 128 amostras; com 32 faixas ambos fazem `malloc` e centenas a milhares de `waits`) e em **prazo de áudio sob carga** (com 32 faixas esticadas pelo Signalsmith, cada volta do loop da região re-inicializa os 32 esticadores ao mesmo tempo dentro da thread de áudio, gerando picos de **10,6 a 14,7 ms** contra prazos de 5,33 ms e 2,67 ms — estourando o prazo em 100% das rodadas).
2. **No modo pré-renderizado (proxy):** o custo na thread de áudio é excelente (mediana 0,18–0,36 ms, pior bloco 0,95 ms mesmo com 32 faixas e 4 efeitos), mas o Signalsmith no Tracktion sofre de dois bugs ainda abertos no projeto oficial ([#473](https://github.com/Tracktion/tracktion_engine/issues/473) e [#474](https://github.com/Tracktion/tracktion_engine/issues/474)): ele **não compensa o atraso interno do algoritmo** (Faixa A a 100→120 BPM atrasa **+109,5 ms** e Faixa B a 128→120 BPM atrasa **+123,9 ms**, deixando as duas faixas permanentemente **14,4 ms fora de sincronia** entre si) e **gera buracos de 91 a 110 ms de silêncio** no começo do clipe, na volta do loop interno e na volta do loop da região. Além disso, enquanto o proxy está sendo gerado ouve-se **silêncio**: no Signalsmith, de 0,2 a 0,3 s para 2 clipes e de 0,6 a 0,75 s para 64 batidas. Quando o arquivo pronto entra, pode haver um estalo, conforme o ponto da onda em que ele entra.
3. **As correções do ramo `feature/v3.6` não resolvem o suficiente:** os 5 commits relevantes trazidos da `feature/v3.6` (especialmente o PR [#463](https://github.com/Tracktion/tracktion_engine/pull/463)) **zeram os buracos e estalos do loop interno do clipe em tempo real** (buraco de 17,88 ms → 0 ms no SoundTouch e de 5,69 ms → 0 ms no Signalsmith), mas **não mexem no modo proxy** (que continua idêntico) e **não corrigem** o desalinhamento de 9,5–30,0 ms nem os picos de 11–15 ms na volta do loop de região com 32 faixas.

### Caminhos para a decisão do dono do projeto

- **Opção A — Manter o Tracktion só com pré-renderização (proxy) e corrigir os bugs #473/#474 (ou pré-renderizar o time-stretch nós mesmos em segundo plano com o Signalsmith):** o gargalo de 32 faixas em tempo real some completamente (pior bloco abaixo de 1 ms), e a precisão interna do Signalsmith já está abaixo de 1 ms por clipe. A condição é aceitar que mudar BPM ou esticamento leva ~0,2–0,7 s em segundo plano (não é instantâneo em tempo real para 32 faixas) e implementar nossa própria pré-renderização/correção de proxy.
- **Opção B — Reabrir o ADR 0003 e partir para motor próprio sobre o JUCE** usando Signalsmith Stretch diretamente (já sob licença MIT). Evita consertar o agendamento de loops e cache do `WaveNodeRealTime`, que exigiria mexer na base do Tracktion.
- **Opção C — Avaliar o Rubber Band** (não medido; ver seção dedicada abaixo): não entra sem aprovação do dono do projeto por ser dependência nova e, dentro do Tracktion, continuaria preso à mesma arquitetura de `WaveNodeRealTime` e `StretchSegment` que causou os picos e buracos.

## Pré-renderização feita por nós (medida depois, por Claude)

O relatório acima apontava esta saída na opção A, sem medi-la. Ela foi medida com o mesmo arranjo, a mesma régua e os mesmos critérios (`--engine prerendered`): o Signalsmith roda fora do Tracktion, em segundo plano, e o Tracktion toca o arquivo pronto como áudio comum, sem esticar nada.

Duas diferenças resolvem os defeitos do proxy do Tracktion:
- `SignalsmithStretch::exact()` compensa o atraso interno da biblioteca, que o Tracktion não compensa.
- Em loop, o trecho é esticado com as repetições vizinhas como contexto, e 10 ms de crossfade escondem a emenda. Não sobra silêncio no começo nem na volta.

| Medida (projeto a 120 BPM) | Controle sem stretch | Proxy do Tracktion (Signalsmith) | **Feita por nós** | Critério |
| --- | --- | --- | --- | --- |
| Batidas simultâneas, diferença entre A e B (mediana / p95 / pior) | 0,00 / 0,00 / 0,00 ms | 14,76 / 15,06 / 15,06 ms | **0,17 / 0,70 / 0,70 ms** | ≤ 5 ms |
| Pior erro de batida | 0,21 ms | 123,93 ms | **0,63 ms** | — |
| Desalinhamento variável | 0,21 ms | 13,97 ms | **0,60 ms** | ≤ 5 ms |
| Batidas perdidas | 0 / 116 | 0 / 116 | **0 / 116** | 0 |
| Maior buraco em uma faixa | 0,50 ms | 109,85 ms | **0,50 ms** | ≤ 1 ms |
| Estalos no começo e no loop do clipe | 0 | 0 | **0** | 0 além do controle |
| Estalos quando a reprodução salta (volta da região / pulo) | 0 / 0 | 0 / 3 | **2 / 1: reprova** | 0 além do controle |
| Tom | 400 / 640 Hz | 400 / 640 Hz | **400 / 640 Hz** | ± 2 Hz |

O resultado é igual com blocos de 256 e 128. **Passa em sincronia, buracos e tom. Reprova no critério de estalos, e só nos saltos.** O critério não foi alterado.

### De onde vêm os estalos nos saltos

Eles não vêm do esticamento. O tom do controle completa ciclos exatos em cada batida, então pular de uma batida para outra não deixa marca. Música de verdade não é assim, e o som esticado também não. Duas medições separam as causas:

| Estalos (volta da região / pulo) | Medido no Tracktion | Corte seco ideal do mesmo arquivo, montado em memória |
| --- | --- | --- |
| Controle, tom que encaixa em cada batida | 0 / 0 | 0 / 0 |
| Controle **sem esticar**, tom que não encaixa (`control_free_phase`) | 2 / 3 | 2 / 3 |
| Feita por nós | 2 / 1 | 2 / 1 |

Sem esticar nada, o mesmo estalo aparece. Nos saltos, o `WaveNode` do Tracktion só suaviza até 40 amostras (menos de 1 ms). O estalo é do transporte e existiria com qualquer solução de time-stretch. Está na issue [#57](https://github.com/rmtanaka2308/deejAi/issues/57), para a F1-5.

### Outros cenários

| Cenário | Resultado |
| --- | --- |
| Arquivo de 44,1 kHz em projeto de 48 kHz | Pior erro 0,41 ms, sem buracos. Os mesmos estalos nos saltos |
| **Projeto a 127,3 BPM** | Pior erro 0,20 ms. **Reprova: queda de 1,25 ms na emenda do loop**, além dos estalos nos saltos |
| Clipe que começa no meio do arquivo (8 batidas adiante) | Pior erro 0,26 ms, sem buracos nem estalos |
| Canais esquerdo e direito diferentes | Isolamento de 113 dB ou mais, sem batida vazando |
| Loop menor que o crossfade ou grande demais | Recusado com erro |

**A queda a 127,3 BPM é do nosso crossfade.** O tom não muda, mas o loop muda de duração. O de 400 Hz passa a ter 3016,5 ciclos, e as duas pontas se encontram em fase oposta e se cancelam. Com 120 e 128 BPM o número de ciclos é inteiro e a queda some. É o pior caso, com um tom puro. Só afeta trecho esticado **em loop**, não uma música tocada inteira. Na fase 3A, escolher o ponto de emenda pela semelhança das pontas deve resolver. Não foi construído nem medido.

**Música inteira:** 480 batidas (4 minutos) levadas de 70, 90, 100, 128, 140 e 174 para 120 BPM. Nenhuma batida se perdeu e o pior erro foi 0,76 ms. Cada música levou de 3,8 a 3,9 s em um núcleo, com leitura e gravação. Com uma compilação rodando ao mesmo tempo, levou de 4,1 a 6,6 s.

**Memória:** o processo da sonda chegou a 561 MB preparando uma música por vez com tudo em memória. Um loop do tamanho de uma música inteira pediria cerca de 804 MB só de áudio (calculado), porque a sonda estica três cópias. A implementação real precisa trabalhar em blocos.

### Custo na thread de áudio (3 rodadas × 3 etapas, sem compilação durante a rodada)

| Cenário (bloco) | Mediana | Pior p99 | Pior bloco | Acima do prazo / perdidos | Com alocação | Esperas |
| --- | --- | --- | --- | --- | --- | --- |
| 2 clipes (256) | 0,03–0,03 ms | 0,08 ms | 0,17 ms | 0 / 0 | 0 de 9 etapas | 0–0 |
| 2 clipes (128) | 0,02–0,04 ms | 0,08 ms | 0,24 ms | 0 / 0 | 0 de 9 etapas | 0–0 |
| 32 faixas × 4 efeitos, 2 arquivos para todas (256) | 0,24–0,28 ms | 0,42 ms | 0,89 ms | 0 / 0 | 2 de 9 etapas | 3–251 |
| 32 faixas × 4 efeitos, 2 arquivos para todas (128) | 0,16–0,18 ms | 0,31 ms | 0,63 ms | 0 / 0 | 1 de 9 etapas | 19–116 |
| 32 faixas × 4 efeitos, um arquivo por faixa (256) | 0,26–0,30 ms | 0,53 ms | 0,72 ms | 0 / 0 | 0 de 9 etapas | 0–0 |
| 32 faixas × 4 efeitos, um arquivo por faixa (128) | 0,17–0,19 ms | 0,34 ms | 0,86 ms | 0 / 0 | 0 de 9 etapas | 0–0 |

- **Um arquivo por faixa passa em tudo.** É o caso parecido com a F0-4, em que cada faixa também tinha o seu arquivo.
- **Muitas faixas no mesmo arquivo alocam de vez em quando.** A pilha de chamadas mostrou a causa: o `juce::ReadWriteLock` do cache de arquivos do Tracktion guarda os leitores em uma lista que cresce com `realloc`. Não tem relação com o time-stretch. Está na issue #40, para ser corrigida junto da F1-5. O relatório atribuiu as alocações do controle aos buffers do `WaveNodeRealTime`; esta trava também é usada naquele caminho, e a causa de lá não foi confirmada.
- As rodadas em que uma compilação começou foram descartadas e repetidas.

### Conferência das medições anteriores

Claude repetiu o alinhamento do proxy com Signalsmith e obteve os mesmos valores. Repetiu também o Signalsmith em tempo real com 32 faixas: picos de 10,0 a 13,2 ms, acima do prazo nas 6 etapas.

Dados: [alinhamento](dados/f1-14-alinhamento-prerenderizado.json), [tempo real](dados/f1-14-rt-prerenderizado.json) e [conferência](dados/f1-14-rt-conferencia-signalsmith.json).

### O que esta saída não resolve
- Mudar o BPM do projeto exige preparar de novo as músicas afetadas. Dá para preparar primeiro o trecho perto do cursor, mas isso não foi construído nem medido.
- Mudar a velocidade ao vivo, com a mão, não é possível. Só interessaria ao DJ humano da fase 5.
- Cada música de 4 minutos em 24 bits ocupa cerca de 69 MB de cache por BPM.
- Qualidade com música de verdade: falta ouvir.

## Critérios definidos antes das medições

Os limites foram escritos em código em [StretchProbe.cpp](../../probes/StretchProbe.cpp) (`StretchCriteria`) antes da primeira execução e não mudaram. O que mudou na revisão foi onde eles se aplicam, por faixa e por região, além da mistura (antes era só na mistura), e a exigência do nível do tom, que só torna a régua mais rigorosa.

| Critério | Meta para "serve para emendas" | Por que importa (sem jargão) |
| --- | --- | --- |
| Desalinhamento variável | ≤ 5,0 ms (e 0 batidas perdidas) | Um atraso *fixo e igual* dá para compensar; um atraso que varia ou muda de uma música para outra faz as batidas soarem duplas (*flamming*). |
| Batidas simultâneas (A e B ao mesmo tempo) | pior diferença ≤ 5,0 ms e nenhum par perdido | É o que se ouve na emenda: as duas músicas batendo juntas. |
| Maior buraco (silêncio), em cada faixa | ≤ 1,0 ms | Qualquer falha maior que 1 ms em um som contínuo já soa como corte ou engasgo. Só conta onde o volume esperado é de pelo menos 25% (−12 dB): o fim de um fade já é quase silêncio. |
| Estalos extras, em cada faixa e região | 0 além do controle sem stretch | O motor não pode acrescentar cliques que não existiriam sem esticamento. |
| Nível do tom medido, em cada faixa | até 3 dB do esperado | Os buracos são comparados com o nível da própria captura. Se ela estiver quase toda muda, a comparação não vale e a medição reprova. Acrescentado na revisão de 20/12. |
| Prazo na thread de áudio | 0 blocos acima do prazo e 0 períodos perdidos | Em 48 kHz, cada bloco de 256 amostras tem 5,33 ms para ficar pronto (2,67 ms com 128). Passar disso gera estalo ou corte na placa de som. |
| Alocações na thread de áudio | 0 após aquecimento (`new` + `malloc`) | Pedir memória do sistema dentro da thread de áudio pode travá-la de forma imprevisível (RNF-02). |

## O que foi medido e como o medidor foi validado

### Arranjo de teste (áudio 100% sintético, semente fixa `0xDEEA1014`, 48 kHz estéreo 24-bit)

- **Projeto em 120 BPM** (1 batida = 500 ms = 24.000 amostras).
- **Clipe A (100 BPM → 120 BPM, +20% de velocidade):** 16 batidas de áudio de origem, colocado nas batidas `0..20` da linha do tempo (20 batidas, então o próprio clipe também faz um **loop interno** na batida 16).
- **Clipe B (128 BPM → 120 BPM, −6,25% de velocidade):** 16 batidas de origem, colocado nas batidas `12..32` (loop interno na batida 28).
- **Emenda (sobreposição):** batidas `12..20` (8 batidas em que os dois clipes tocam juntos, com crossfade de 4 batidas no teste contínuo e nos WAVs de audição).
- **Loop da região (transporte):** batidas `0..32` (16 s), tocado por **2,5 voltas seguidas (80 batidas)** e depois submetido a **3 pulos de posição (seek)** nas batidas 6 (meio de A), 15 (emenda A+B) e 22 (meio de B) — total de **116 ataques esperados** por combinação (acima do mínimo de 64 batidas).
- **Dois sinais sintéticos**, com a Faixa A só no canal esquerdo e a Faixa B só no direito, para que uma não esconda o defeito da outra:
  1. *Cliques ortogonais* (rajadas percussivas de 12 ms em 2000 Hz na Faixa A e 4000 Hz na Faixa B): permitem medir o instante exato de ataque de A e B separadamente, mesmo quando os dois tocam juntos na emenda.
  2. *Tons contínuos* (400 Hz na Faixa A e 640 Hz na Faixa B, com número exato de ciclos por batida e por loop): permitem medir buracos (queda > 20 dB no RMS deslizante de 0,5 ms), estalos (pico na segunda diferença acima de 0,025, ~10× o teto analítico do sinal liso) e preservação de tom (RF-17).
- **Medição controlada por blocos:** o alinhamento e a continuidade foram medidos passando pela interface hospedada (`HostedAudioDeviceInterface::processBlock`), sem usar `Renderer` offline, para não esconder defeitos da volta do loop. Os leitores em cache foram aquecidos antes da captura de alinhamento para não misturar carregamento frio de disco (issue [#556](https://github.com/Tracktion/tracktion_engine/issues/556)) com o comportamento do esticador.

### Validação do medidor (controle positivo e controle sem stretch)

O `stretch_probe --selftest` (no `ctest` como `stretch.control`) confere a própria régua com defeitos plantados e com o mesmo arranjo em 120 BPM sem esticamento ([f1-14-selftest.json](dados/f1-14-selftest.json)). Se a régua deixar passar um defeito, o teste falha. Nas capturas hospedadas sem ritmo de placa de som, o corte por uso de CPU do `DeviceManager` é desativado (como no `EnginePlayer` do próprio Tracktion) e cada bloco confere se houve leitura perdida ou corte por CPU: medições invalidadas são repetidas até 3 vezes e falham com `measurement_invalid_*` se todas forem inválidas, enquanto qualquer defeito com captura íntegra reprova na primeira tentativa.

| Verificação | Plantado / esperado | Medido | Resultado |
| --- | --- | --- | --- |
| Atraso constante | +7,50 ms, variação 0 | +7,500 ms, variação 0,000003 ms | Passou |
| Desvio crescente | variação 7,50 ms | 7,500 ms | Passou |
| Buraco de silêncio | 2,50 ms | 2,69 ms | Passou |
| Estalo (degrau) | 1 estalo | 1 estalo | Passou |
| Uma batida de B apagada na emenda | reprovar | 1 batida e 1 par perdidos, reprovado | Passou |
| 50 ms de B apagados na emenda | reprovar | buraco de 50,1 ms, reprovado | Passou |
| Um estalo a mais em uma região | reprovar | 1 estalo, reprovado | Passou |
| Silêncio no começo e logo após um pulo | reprovar | 5,2 ms em cada, reprovado | Passou |
| 5 ms de silêncio em quatro pontos entre 420 e 553 ms, onde uma região de medida passa para a outra | reprovar | 5,2 ms em cada, reprovado | Passou |
| Últimos 24 s de 40 s mudos | reprovar | nível do tom zerado, reprovado | Passou |
| Um estalo em uma região, com um controle que só estala nas outras | reprovar só por essa região | reprovado só por ela | Passou |
| Controle no Tracktion (sem stretch, 116 batidas) | 0 ms, sem buracos, 400/640 Hz | mediana 0,000 ms, variável 0,21 ms, buraco de 0,50 ms, 400/640 Hz | Passou |

Os buracos plantados saem até 0,2 ms maiores porque a régua usa uma janela de 0,5 ms.

**Estalos no controle:** com uma faixa por canal, o controle não tem estalo em nenhuma região, porque o tom dele fecha ciclos exatos em cada batida. A tabela abaixo conta, portanto, todos os estalos.

**Quantas sondas rodar juntas:** no máximo 3. Com 11 ao mesmo tempo, até o controle reprovou, porque a leitura de arquivo do Tracktion desiste depois de 3 ms e toca silêncio. Essas rodadas foram descartadas.

## Tabela principal: alinhamento, silêncio e estalos (blocos de 256, 48 kHz)

Fontes brutas: [f1-14-alinhamento-base.json](dados/f1-14-alinhamento-base.json) e [f1-14-alinhamento-v36.json](dados/f1-14-alinhamento-v36.json). Em todas as combinações o tom foi preservado exatamente dentro da resolução do medidor (`400,0 Hz` e `640,0 Hz`).

| Combinação | Atraso (mediana A / B) | Batidas simultâneas: diferença entre A e B (mediana / p95 / pior) | Desalinhamento variável (todas / A / B) | Batidas perdidas | Maior buraco (início / loop do clipe / loop da região / pulo) | Estalos fora dos saltos | Estalos nos saltos (volta / pulo) | Passa? |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Controle (sem stretch) | 0,00 / 0,00 ms | 0,00 / 0,00 / 0,00 ms | 0,21 / 0,21 / 0,21 ms | 0 / 116 | 0,00 / 0,00 / 0,00 / 0,50 ms | 0 | 0 / 0 | Controle |
| **SoundTouch proxy** (base) | −5,19 / −16,25 ms | 12,00 / 16,31 / 16,31 ms | 10,50 / 6,37 / 16,06 ms | 3 / 116 | 0,00 / 11,40 / 0,00 / 3,42 ms | 0 | 2 / 3 | **Não** |
| **SoundTouch proxy** (v3.6) | −5,19 / −16,25 ms | 12,00 / 16,31 / 16,31 ms | 10,50 / 6,37 / 16,06 ms | 3 / 116 | 0,00 / 11,40 / 0,00 / 3,42 ms | 0 | 2 / 3 | **Não** |
| **SoundTouch tempo real** (base) | −5,27 / −16,25 ms | 12,04 / 15,10 / 15,25 ms | 9,41 / 5,46 / 16,38 ms | 2 / 116 | 0,00 / 17,88 / 0,00 / 5,90 ms | 4 | 2 / 3 | **Não** |
| **SoundTouch tempo real** (v3.6) | −5,29 / −16,25 ms | 10,46 / 14,38 / 14,44 ms | 9,53 / 5,47 / 16,38 ms | 2 / 116 | 0,00 / 0,00 / 0,00 / 0,00 ms | 0 | 2 / 3 | **Não** |
| **Signalsmith proxy** (base) | +109,47 / +123,91 ms | 14,76 / 15,06 / 15,06 ms | 13,97 / 0,81 / 0,29 ms | 0 / 116 | 102,44 / 109,85 / 102,48 / 0,00 ms | 0 | 0 / 3 | **Não** |
| **Signalsmith proxy** (v3.6) | +109,47 / +123,91 ms | 14,76 / 15,06 / 15,06 ms | 13,97 / 0,81 / 0,29 ms | 0 / 116 | 102,44 / 109,85 / 102,48 / 0,00 ms | 0 | 0 / 3 | **Não** |
| **Signalsmith tempo real** (base) | −7,11 / +3,64 ms | 9,77 / 26,89 / 26,97 ms | 29,43 / 27,69 / 10,32 ms | 7 / 116 | 0,00 / 5,69 / 0,00 / 21,19 ms | 1 | 2 / 2 | **Não** |
| **Signalsmith tempo real** (v3.6) | −5,93 / +3,64 ms | 9,77 / 34,95 / 35,45 ms | 29,97 / 28,63 / 10,32 ms | 4 / 116 | 0,00 / 0,00 / 0,00 / 0,00 ms | 0 | 1 / 2 | **Não** |

### Detalhe de atraso por região da linha do tempo (mediana / pior caso / variável, em ms)

| Combinação | Início do clipe | Meio | Loop do clipe | Emenda (A+B) | Após loop região | Após pulo (seek) |
| --- | --- | --- | --- | --- | --- | --- |
| Controle (sem stretch) | 0,00 / 0,00 / 0,00 | 0,00 / 0,00 / 0,00 | 0,00 / 0,00 / 0,00 | 0,00 / 0,00 / 0,00 | 0,00 / 0,00 / 0,00 | 0,00 / +0,21 / 0,21 |
| SoundTouch proxy (base) | −7,23 / −17,58 / 10,35 | −10,65 / −17,75 / 8,64 | −1,95 / −5,08 / 3,13 | −9,10 / −18,00 / 8,92 | −3,95 / −9,31 / 5,36 | −9,33 / −17,17 / 10,52 (3 perd.) |
| SoundTouch proxy (v3.6) | −7,23 / −17,58 / 10,35 | −10,65 / −17,75 / 8,64 | −1,95 / −5,08 / 3,13 | −9,10 / −18,00 / 8,92 | −3,95 / −9,31 / 5,36 | −9,33 / −17,17 / 10,52 (3 perd.) |
| SoundTouch tempo real (base) | −7,23 / −17,58 / 10,35 | −10,66 / −17,75 / 8,65 | −0,22 / −0,23 / 0,01 | −9,23 / −18,06 / 9,00 | −4,05 / −9,37 / 5,32 | −9,18 / −17,69 / 9,37 (2 perd.) |
| SoundTouch tempo real (v3.6) | −7,23 / −17,58 / 10,35 | −10,66 / −17,75 / 8,65 | −9,61 / −16,35 / 6,91 | −9,23 / −18,06 / 9,00 | −4,05 / −9,37 / 5,32 | −9,54 / −17,69 / 9,72 (2 perd.) |
| Signalsmith proxy (base) | +116,81 / +123,93 / 7,12 | +109,73 / +123,93 / 14,20 | +116,78 / +123,62 / 6,83 | +109,96 / +123,93 / 13,97 | +109,86 / +109,98 / 0,14 | +116,80 / +123,93 / 8,13 |
| Signalsmith proxy (v3.6) | +116,81 / +123,93 / 7,12 | +109,73 / +123,93 / 14,20 | +116,78 / +123,62 / 6,83 | +109,96 / +123,93 / 13,97 | +109,86 / +109,98 / 0,14 | +116,80 / +123,93 / 8,13 |
| Signalsmith tempo real (base) | 0,00 / +16,70 / 16,70 | −6,31 / +19,33 / 25,64 | +3,64 / +3,64 / 0,00 (2 perd.) | −5,13 / +20,58 / 25,71 | −9,36 / −9,56 / 0,28 (2 perd.) | +3,47 / −34,56 / 38,04 (3 perd.) |
| Signalsmith tempo real (v3.6) | 0,00 / +16,70 / 16,70 | −6,40 / +19,33 / 25,72 | −0,43 / +21,05 / 21,48 | +3,64 / +22,06 / 18,42 | −9,36 / −9,56 / 0,28 (2 perd.) | +3,47 / −34,56 / 38,04 (2 perd.) |

### Por que cada algoritmo falhou em alinhamento

- **Signalsmith proxy:** dentro de uma faixa isolada, a variação é mínima (`0,81 ms` em A e `0,29 ms` em B). O problema é que `AudioClipBase::ProxyRenderingInfo::render` não compensa a latência do Signalsmith (`inputLatency / speedRatio + outputLatency`). Como a primeira parcela divide pela razão de velocidade, a Faixa A (`1,2×`) atrasa `60 / 1,2 + 60 = 110 ms` (medido: `109,47 ms`) e a Faixa B (`0,9375×`) atrasa `60 / 0,9375 + 60 = 124 ms` (medido: `123,91 ms`). **Duas músicas com BPMs originais diferentes ficam 14,4 ms desencontradas o tempo todo.** E como cada volta do loop interno cria um `StretchSegment` novo com um esticador zerado, surgem ~110 ms de silêncio a cada volta (issue [#474](https://github.com/Tracktion/tracktion_engine/issues/474)).
- **Signalsmith tempo real:** acumula dois bugs abertos do Tracktion:
  1. `SignalsmithStretcher::getFramesNeeded()` arredonda para inteiro a cada bloco sem carregar o resto fracionário (issue [#473](https://github.com/Tracktion/tracktion_engine/issues/473)), fazendo as batidas escorregarem continuamente ao longo do clipe. Com o patch v3.6 `#463`, que remove o reset no loop interno, o desvio continua acumulando após a batida 16 (na zona `clip_loop`, a base perde 2 batidas e as demais erram 3,64 ms; com o patch nenhuma se perde, mas o pior erro é 21,05 ms).
  2. `TimeStretchReader::primeStretcher()` descarta `(position - backupPos) + latencySamples` amostras de saída tratando entrada e saída como 1:1 (issue [#555](https://github.com/Tracktion/tracktion_engine/issues/555)), o que erra quando `speed != 1` e chega a cortar o primeiro ataque logo após a volta do loop da região (2 batidas perdidas, na base e na v3.6) e após seek. No total, a base perde 7 batidas de 116 e a v3.6 perde 4.
- **SoundTouch (proxy e tempo real):** `SoundTouchStretcher` não implementa `getLatencySamples()` (retorna 0), e o algoritmo WSOLA (busca por correlação em janelas de 60 ms / 25 ms no modo `soundtouchBetter`) desloca ataques conforme o encaixe da janela, gerando 5,5–16,4 ms de variação por faixa e cerca de 11 ms de diferença entre 100→120 e 128→120 BPM.

## Modo pré-renderizado (proxy): tempo de preparo e o que se ouve enquanto gera

Medido no modo `proxy` (48 kHz estéreo, sem cache prévio):

| Esticador | 1 clipe (16 batidas, 1ª geração¹) | 1 clipe (64 batidas, 32 s) | 2 clipes simultâneos (20 batidas cada) | O que se ouve enquanto gera | Tempo até o 1º áudio | Curvatura na entrada do proxy |
| --- | --- | --- | --- | --- | --- | --- |
| SoundTouch (base) | 686 ms | 165 ms | 63 ms | **Silêncio** (10 de 10 blocos mudos) | 78 ms | 0,009 |
| SoundTouch (v3.6) | 681 ms | 174 ms | 75 ms | **Silêncio** (12 de 12 blocos mudos) | 86 ms | 0,132 (estalo) |
| Signalsmith (base) | 774 ms | 579 ms | 196 ms | **Silêncio** (36 de 36 blocos mudos) | 196 ms | 0,056 (estalo) |
| Signalsmith (v3.6) | 818 ms | 748 ms | 227 ms | **Silêncio** (40 de 40 blocos mudos) | 233 ms | 0,020 |

Acima de 0,025 a régua conta um estalo.

¹A primeira geração em um `Edit` novo inclui o temporizador de 600 ms de `AudioClipBase::createNewProxyAsync` quando o clipe muda de modo antes de disparar o job de renderização.

**Resumo prático:** no modo proxy padrão do Tracktion, o usuário ouve **silêncio** até o arquivo ficar pronto: cerca de 0,2 s para um trecho de 10 s e de 0,6 a 0,75 s para um de 32 s no Signalsmith. Em uma das rodadas anteriores, o Signalsmith (v3.6) começou a soar um pouco antes de os dois arquivos terminarem.

**O estalo na entrada não é certo.** O Tracktion reinicia a reprodução (`restartPlayback`) para trocar de arquivo, e o resultado depende do ponto da onda em que a troca cai. Em três rodadas do Signalsmith (base) a curvatura foi 0,090, 0,001 e 0,056: estalou em duas. Só a última está nos dados. Os tempos de preparo também variam entre rodadas.

## Custo na thread de áudio (tempo real: 3 rodadas completas por configuração)

Todas as 108 rodadas em tempo real foram executadas em Release no PC do dono do projeto (16 threads), **sem nenhuma compilação paralela** e com **carga de CPU da máquina em 0%** medida antes de cada rodada. Cada rodada tem 3 etapas de 2 s (com 1,5 s de aquecimento antes de cada etapa, cruzando a volta do loop da região em 16,0 s):

1. `baseline_looped`: tocando em loop.
2. `move_stretched_clip`: movendo um clipe esticado a cada 150 ms enquanto outros clipes esticados tocam.
3. `split_stretched_clip_undo`: dividindo um clipe esticado e desfazendo a cada 150 ms enquanto outros tocam.

Dados brutos: [f1-14-rt-base-2faixas.json](dados/f1-14-rt-base-2faixas.json), [f1-14-rt-base-32faixas.json](dados/f1-14-rt-base-32faixas.json), [f1-14-rt-v36-2faixas.json](dados/f1-14-rt-v36-2faixas.json) e [f1-14-rt-v36-32faixas.json](dados/f1-14-rt-v36-32faixas.json).

### Resumo: 2 clipes esticados (sem efeitos) — pior caso nas 3 rodadas × 3 etapas

| Combinação (bloco / prazo) | Mediana (faixa 3 rod.) | Pior p99 | Pior bloco | Acima prazo / perdidos | Blocos mudos | Alocações (`new`+`malloc`) | Esperas (`waits`) | Passa RT? |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Controle (256 / 5,33 ms) | 0,046–0,076 ms | 0,162 ms | 0,319 ms | 0 / 0 | 0 | 0 | 0 | Sim |
| Controle (128 / 2,67 ms) | 0,030–0,050 ms | 0,138 ms | 1,046 ms | 0 / 0 | 0 | 0 | 0 | Sim |
| SoundTouch proxy — base (256) | 0,033–0,071 ms | 0,115 ms | 0,153 ms | 0 / 0 | 0 | 0 | 0–1 | Sim |
| SoundTouch proxy — base (128) | 0,027–0,048 ms | 0,135 ms | 0,224 ms | 0 / 0 | 0 | 0 | 0–3 | Sim |
| SoundTouch proxy — v3.6 (256) | 0,060–0,064 ms | 0,106 ms | 0,247 ms | 0 / 0 | 0 | 0 | 0–1 | Sim |
| SoundTouch proxy — v3.6 (128) | 0,042–0,050 ms | 0,114 ms | 0,487 ms | 0 / 0 | 0 | 0 | 0–1 | Sim |
| SoundTouch RT — base (256) | 0,035–0,105 ms | 0,389 ms | 0,575 ms | 0 / 0 | 0 | 0 | 0 | Sim |
| SoundTouch RT — base (128) | 0,030–0,048 ms | 0,304 ms | 0,667 ms | 0 / 0 | 0 | **5** (toda etapa/rod.) | 0 | **Não** |
| SoundTouch RT — v3.6 (256) | 0,061–0,080 ms | 0,352 ms | 0,544 ms | 0 / 0 | 0 | 0 | 0 | Sim |
| SoundTouch RT — v3.6 (128) | 0,044–0,070 ms | 0,338 ms | 0,566 ms | 0 / 0 | 0 | **5** (toda etapa/rod.) | 0 | **Não** |
| Signalsmith proxy — base (256) | 0,044–0,068 ms | 0,160 ms | 0,477 ms | 0 / 0 | **5** (toda etapa) | 0 | 0 | **Não** |
| Signalsmith proxy — base (128) | 0,027–0,049 ms | 0,100 ms | 0,300 ms | 0 / 0 | **11** (toda etapa) | 0 | 0–1 | **Não** |
| Signalsmith proxy — v3.6 (256) | 0,061–0,077 ms | 0,166 ms | 0,300 ms | 0 / 0 | **5** (toda etapa) | 0 | 0–1 | **Não** |
| Signalsmith proxy — v3.6 (128) | 0,041–0,048 ms | 0,089 ms | 0,442 ms | 0 / 0 | **11** (toda etapa) | 0 | 0–2 | **Não** |
| Signalsmith RT — base (256) | 0,154–0,186 ms | 0,416 ms | 0,852 ms | 0 / 0 | 0 | 0 | 0 | Sim |
| Signalsmith RT — base (128) | 0,076–0,086 ms | 0,308 ms | 0,606 ms | 0 / 0 | 0 | 0 | 0–1 | Sim |
| Signalsmith RT — v3.6 (256) | 0,174–0,185 ms | 0,341 ms | 0,516 ms | 0 / 0 | 0 | 0 | 0 | Sim |
| Signalsmith RT — v3.6 (128) | 0,070–0,095 ms | 0,340 ms | 0,805 ms | 0 / 0 | 0 | 0 | 0 | Sim |

### Resumo: 32 faixas esticadas × 4 efeitos (EQ, compressor, delay, reverb) — pior caso nas 3 rodadas × 3 etapas

| Combinação (bloco / prazo) | Mediana (faixa 3 rod.) | Pior p99 | Pior bloco | Acima prazo / perdidos (por etapa) | Blocos mudos | Alocações (`new`+`malloc`) | Esperas (`waits`) | Passa RT? |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Controle `WaveNodeRealTime` (256) | 0,324–0,355 ms | 0,582 ms | 0,803 ms | 0 / 0 | 0 | **13–24 `malloc`** | **924–2727** | **Não¹** |
| Controle `WaveNodeRealTime` (128) | 0,216–0,233 ms | 0,393 ms | 0,882 ms | 0 / 0 | 0 | **3–11 `malloc`** | **249–1323** | **Não¹** |
| SoundTouch proxy — base (256) | 0,321–0,361 ms | 0,557 ms | 0,898 ms | 0 / 0 | 0 | 0 | 0–16 | **Sim** |
| SoundTouch proxy — base (128) | 0,199–0,251 ms | 0,462 ms | 0,680 ms | 0 / 0 | 0 | 0 | 0–229 | **Sim** |
| SoundTouch proxy — v3.6 (256) | 0,286–0,358 ms | 0,573 ms | 0,762 ms | 0 / 0 | 0 | 0 | 0–2 | **Sim** |
| SoundTouch proxy — v3.6 (128) | 0,181–0,212 ms | 0,372 ms | 0,945 ms | 0 / 0 | 0 | 0 | 0–1 | **Sim** |
| SoundTouch RT — base (256) | 0,325–0,439 ms | 1,493 ms | 1,712 ms | 0 / 0 | 0 | **1–11 `malloc`** | **386–647** | **Não** |
| SoundTouch RT — base (128) | 0,202–0,223 ms | 1,153 ms | 1,340 ms | 0 / 0 | 0 | **2–9 `malloc`** | **381–1633** | **Não** |
| SoundTouch RT — v3.6 (256) | 0,285–0,366 ms | 1,305 ms | 1,682 ms | 0 / 0 | 0 | **0–10 (`1 new` em R1)** | **398–1326** | **Não** |
| SoundTouch RT — v3.6 (128) | 0,183–0,261 ms | 1,276 ms | 1,844 ms | 0 / 0 | 0 | **0–10 `malloc`** | **223–979** | **Não** |
| Signalsmith proxy — base (256) | 0,322–0,363 ms | 0,512 ms | 0,752 ms | 0 / 0 | 0² | 0 | 0–2 | **Sim²** |
| Signalsmith proxy — base (128) | 0,207–0,307 ms | 0,599 ms | 0,798 ms | 0 / 0 | 0² | 0 | 0–11 | **Sim²** |
| Signalsmith proxy — v3.6 (256) | 0,297–0,357 ms | 0,512 ms | 0,801 ms | 0 / 0 | 0² | **0 (R1 split: `1+2`)**³ | 0 | **2/3 rod.³** |
| Signalsmith proxy — v3.6 (128) | 0,181–0,247 ms | 0,442 ms | 0,717 ms | 0 / 0 | 0² | 0 | 0–1 | **Sim²** |
| **Signalsmith RT — base (256)** | 0,925–1,115 ms | 1,983 ms | **14,744 ms** | **1 / 1 (100% etapas)** | 0 | **11–19 `malloc`** | **462–1474** | **Não** |
| **Signalsmith RT — base (128)** | 0,428–0,564 ms | 1,812 ms | **14,104 ms** | **1 / 3–4 (100% etapas)** | **1** | **8–35 `malloc`** | **661–1312** | **Não** |
| **Signalsmith RT — v3.6 (256)** | 0,809–0,940 ms | 1,763 ms | **14,604 ms** | **1 / 1 (100% etapas)** | 0 | **9–27 `malloc`** | **1403–2258** | **Não** |
| **Signalsmith RT — v3.6 (128)** | 0,370–0,484 ms | 1,650 ms | **14,372 ms** | **1 / 2–4 (100% etapas)** | **0–1** | **0–17 `malloc`** | **375–1508** | **Não** |

Notas sobre os achados acima:
1. **Descoberta importante fora do esticamento:** mesmo no **controle sem time-stretch**, quando 32 faixas rodam via `WaveNodeRealTime` (`setUsesProxy(false)`) compartilhando os 2 WAVs de origem, aparecem `3–24` chamadas `malloc` e `249–2727` `waits` na thread de áudio — diferentemente do modo proxy (`WaveNode`), onde cada clipe tem seu próprio arquivo e não usa os scratch buffers do `WaveNodeRealTime`, zerando alocações e esperas.
2. **Por que `signalsmith/proxy` marcou `silent_blocks = 0` em 32 faixas e `5`/`11` em 2 faixas:** em 32 faixas há Reverb e Delay ativos em cada canal, cuja cauda preenche numericamente os 104 ms de silêncio do proxy na volta do loop (mantendo o pico acima de `1e-6`), escondendo um buraco real que aparece claramente em 2 faixas sem efeitos.
3. **Rodada ruim relatada explicitamente:** na Rodada 1 de `signalsmith/proxy` com `v3.6` (32 faixas, bloco 256), a etapa `split_stretched_clip_undo` registrou `1` alocação `new` + `2` `malloc` na thread de áudio (`passed: false`); nas Rodadas 2 e 3 foram `0+0`.
4. **Causa do pico de 11–15 ms no Signalsmith tempo real com 32 faixas:** quando o transporte volta de `16,0 s` para `0,0 s` no loop da região, o `PlayHead` dá um salto para trás e cada um dos 32 `TimeStretchReader` chama `timeStretcher.reset()` + `primeStretcher()` **sincronamente dentro da callback de áudio**, processando ~150 ms de áudio de aquecimento de uma só vez.

### Resumo de todas as 3 rodadas em tempo real (pior bloco em ms: R1 / R2 / R3)

| Cenário | Bloco | Base (R1 / R2 / R3) | Com patches v3.6 (R1 / R2 / R3) |
| --- | --- | --- | --- |
| 2 clipes — Controle | 256 / 128 | 0,32 / 0,30 / 0,18 · 0,50 / 1,05 / 0,20 | — |
| 2 clipes — SoundTouch proxy | 256 / 128 | 0,13 / 0,15 / 0,10 · 0,22 / 0,18 / 0,22 | 0,25 / 0,24 / 0,20 · 0,49 / 0,21 / 0,32 |
| 2 clipes — SoundTouch RT | 256 / 128 | 0,37 / 0,54 / 0,58 · 0,36 / 0,67 / 0,42 (alloc=5) | 0,54 / 0,53 / 0,49 · 0,43 / 0,57 / 0,42 (alloc=5) |
| 2 clipes — Signalsmith proxy | 256 / 128 | 0,27 / 0,19 / 0,48 (sil=5) · 0,17 / 0,24 / 0,30 (sil=11) | 0,29 / 0,30 / 0,24 (sil=5) · 0,27 / 0,44 / 0,21 (sil=11) |
| 2 clipes — Signalsmith RT | 256 / 128 | 0,45 / 0,56 / 0,85 · 0,58 / 0,61 / 0,51 | 0,52 / 0,43 / 0,47 · 0,64 / 0,50 / 0,80 |
| 32 faixas — Controle RT | 256 / 128 | 0,68 / 0,63 / 0,80 · 0,88 / 0,53 / 0,55 (malloc>0) | — |
| 32 faixas — SoundTouch proxy | 256 / 128 | 0,77 / 0,90 / 0,71 · 0,66 / 0,68 / 0,54 | 0,76 / 0,55 / 0,68 · 0,95 / 0,50 / 0,50 |
| 32 faixas — SoundTouch RT | 256 / 128 | 1,63 / 1,68 / 1,71 · 1,32 / 1,34 / 1,24 (malloc>0) | 1,68 / 1,44 / 1,38 · 1,32 / 1,84 / 1,30 (malloc>0) |
| 32 faixas — Signalsmith proxy | 256 / 128 | 0,71 / 0,75 / 0,65 · 0,80 / 0,68 / 0,58 | 0,79 (R1 alloc 1+2) / 0,80 / 0,74 · 0,72 / 0,56 / 0,47 |
| 32 faixas — Signalsmith RT | 256 / 128 | **13,85 / 14,74 / 14,22 · 14,10 / 13,79 / 12,61** | **13,39 / 14,60 / 10,92 · 13,95 / 14,37 / 11,01** |

Mover ou dividir um clipe esticado enquanto outro toca **não piorou** o tempo de bloco nem causou cortes extras no modo proxy (o patch `0001` já evita `releaseFile` desnecessário, e a interface ficou parada no máximo ~1–12 ms).

## Correções do ramo `feature/v3.6` do Tracktion testadas

Inspecionamos todos os 25 commits que estão à frente do nosso commit fixo (`7fc40718905c2e98804584831725cb39810681e5`) na branch `feature/v3.6` do repositório oficial. Os 5 commits diretamente ligados a time-stretch, reamostragem e troca de grafo **encaixaram sem nenhum conflito** e foram isolados em [third_party/tracktion/experimental/v3.6/](../../third_party/tracktion/experimental/v3.6/), desligados por padrão (`-DDEEJAI_TRACKTION_EXPERIMENTAL_V36_PATCHES=OFF`):

| Patch experimental | Commit oficial (`feature/v3.6`) | O que muda | Efeito medido |
| --- | --- | --- | --- |
| `0101-v36-sinc-resampler-speed.patch` | `ed2cc8d1f4efff8e88e0c4736fbeda416c27edf7` (PR #464) | Corrige `readPosition` do reamostrador sinc quando velocidade ≠ 1 | Sem impacto direto (nosso teste usa Lagrange padrão a 48 kHz); pré-requisito limpo do seguinte |
| `0102-v36-lagrange-resampler-boundaries.patch` | `8cdd29d0fd0b929246b2a93b1b8589eee88b27cd` (PR #466) | Mantém posição fracionária no `LagrangeResamplerReader` entre blocos | Estabiliza a leitura abaixo do esticador sem pular amostras nas fronteiras de bloco |
| `0103-v36-beat-based-loop-timestretch.patch` | `6160d9ffa3945e4eeff8736b18038204d63b13d1` (PR #463) | Move o loop interno de clipes `autoTempo` para abaixo do esticador (`AudioFileCacheReader`), evitando resetar o esticador a cada volta do clipe | **Maior ganho medido:** zera os buracos e estalos no loop interno do clipe em tempo real (SoundTouch: `17,88 ms → 0 ms`, `4 → 0` estalos; Signalsmith: `5,69 ms → 0 ms`, `1 → 0` estalo). **Não** afeta proxy nem loop do transporte |
| `0104-v36-warped-loop-timestretch.patch` | `ff23fbe57b80d459b58e9701c96f26a15473c248` (PR #465) | Estende o mesmo loop contínuo para clipes com warp map | Encaixa limpo sobre o #463; não exercitado diretamente (sem warp markers) |
| `0105-v36-node-player-setnode-no-drop.patch` | `8c2c9f93d5752bde13d57a8b7f20f45f310af0d3` (PR #527) | Evita travar `processMutex` em `createThreads()` ao trocar o grafo com mesmo nº de threads | Sem perda de bloco ao mover/dividir clipes esticados (já estava zerado em 256/128 na base) |

### O que **não** está na `feature/v3.6` (e por que ainda falha)

- **Issue [#473](https://github.com/Tracktion/tracktion_engine/issues/473) (aberta):** `SignalsmithStretcher::getFramesNeeded()` arredonda por bloco sem carregar o resto fracionário → causa o drift progressivo medido em tempo real.
- **Issue [#474](https://github.com/Tracktion/tracktion_engine/issues/474) (aberta):** `SignalsmithStretcher` offline não usa `outputSeek()` e `ProxyRenderingInfo::render` recria o esticador a cada segmento → causa o atraso de 109,5 / 123,9 ms (14,4 ms de descompasso A vs B) e os buracos de 91–110 ms no modo proxy.
- **Issues [#555](https://github.com/Tracktion/tracktion_engine/issues/555), [#556](https://github.com/Tracktion/tracktion_engine/issues/556) e [#557](https://github.com/Tracktion/tracktion_engine/issues/557) (abertas):** `TimeStretchReader::primeStretcher()` erra a escala de entrada/saída quando `speed != 1` (cortando ataques e deslocando batidas após seeks e voltas de loop), além de problemas com cache miss.
- **Loop de região do transporte em tempo real (32 faixas):** quando o transporte volta ao início do loop, todos os 32 `TimeStretchReader` refazem `primeStretcher()` dentro da thread de áudio (pico de 11–15 ms). Resolver isso em tempo real exigiria mudar como o motor agenda e pré-carrega leitores de áudio nas voltas do transporte — **mudança na base do motor**, ponto em que paramos e relatamos conforme os limites desta tarefa.
- **Commit `df62d7ddc1` (PR #462) e `d78ab7d6f9` (PR #494) da `feature/v3.6`:** não foram trazidos como patches experimentais porque tocam 25+ arquivos (incluindo `BREAKING-CHANGES.md`, `PlayHead`, `Tempo.h`, `EditPlaybackContext`) e tratam de mudar o BPM do *projeto* durante a reprodução, não de emendas em BPM fixo.

## Rubber Band (não medido — apenas por documentação)

O Rubber Band **não está na árvore do Tracktion** e exigiría aprovação do dono do projeto como dependência nova (regra 6 do `AGENTS.md`). O que se sabe por documentação e pelo código do wrapper em `tracktion_TimeStretch.cpp`:

- **Licença:** GPLv2+ (opção livre) ou comercial — compatível com a AGPLv3 do deejAi.
- **Qualidade esperada:** é referência em DAWs livres para preservar transientes (modo `rubberbandPercussive` vs `rubberbandMelodic`), potencialmente melhor que SoundTouch em bateria e ataques secos.
- **Limite no Tracktion:** o wrapper `RubberBandStretcher` do Tracktion usa sempre `OptionProcessRealTime` e não implementa `getLatencySamples()` (tenta compensar `getStartDelay()` internamente com `numSamplesToDrop` e `getPreferredStartPad()`). Ainda assim, rodando dentro do Tracktion, ele continuaria sujeito a `StretchSegment` (um esticador novo por segmento de loop no proxy), à re-inicialização síncrona na thread de áudio nas voltas de loop do transporte (`WaveNodeRealTime`), e às travas/alocações de `WaveNodeRealTime` em 32 faixas. Ou seja, trocar só a biblioteca não elimina os gargalos estruturais do Tracktion. **Não foi compilado nem medido.**

## O que só o dono do projeto pode julgar ouvindo

Números capturam atraso, silêncio e estalos, mas só ouvindo dá para julgar:

1. **Qualidade musical dos ataques (bumbo e chimbal):** se o SoundTouch cria eco/duplicação de ataque (*pre-echo* / *flamming*) e se o Signalsmith amolece demais o impacto do bumbo nos saltos de 100→120 e 128→120 BPM.
2. **Qualidade tonal dos acordes contínuos:** se há modulação metálica (*phasiness* / *warble*) no pad harmônico do Signalsmith ou tremulação rítmica no SoundTouch.
3. **Sensação da emenda (batidas 12 a 20):** se o descompasso medido (10 a 15 ms entre batidas simultâneas) já estraga o encaixe rítmico ao ouvido e o quanto o buraco de ~110 ms do Signalsmith proxy incomoda na volta do loop.
4. **Diferença audível dos patches `v3.6`:** comparar `base_signalsmith_realtime.wav` vs `v36_signalsmith_realtime.wav` na batida 16 (8 s) e na batida 28 (14 s), onde o corte do loop interno some.

### Comando para gerar os WAVs de comparação (não versionados)

```powershell
# Versão padrão (sem patches experimentais v3.6) -> gera base_*.wav
.\out\wr\probes\stretch_probe.exe --export-wavs out/stretch_wavs

# Versão com patches experimentais v3.6 -> gera v36_*.wav
.\out\wr_v36\probes\stretch_probe.exe --export-wavs out/stretch_wavs
```

Os arquivos são gravados em `out/stretch_wavs/` (pasta ignorada pelo Git): `base_control_realtime.wav`, `base_soundtouch_proxy.wav`, `base_soundtouch_realtime.wav`, `base_signalsmith_proxy.wav`, `base_signalsmith_realtime.wav` e os equivalentes `v36_*.wav` (48 batidas / 24 s cada, cobrindo início, loop interno em 8 s e 14 s, emenda entre 6 s e 10 s, e volta do loop da região em 16 s).

## Como repetir

```powershell
# 1. Build normal (com Signalsmith compilado, patches experimentais v3.6 DESLIGADOS) + ctest (inclui stretch.control)
.\build.cmd release

# 2. Medição determinística de alinhamento, buracos, estalos e proxy (versão base)
.\out\wr\probes\stretch_probe.exe --measure-alignment --engine signalsmith --mode proxy --block 256
.\out\wr\probes\stretch_probe.exe --measure-alignment --engine signalsmith --mode realtime --block 256
.\out\wr\probes\stretch_probe.exe --measure-alignment --engine soundtouch --mode proxy --block 256
.\out\wr\probes\stretch_probe.exe --measure-alignment --engine soundtouch --mode realtime --block 256

.\out\wr\probes\stretch_probe.exe --measure-alignment --engine prerendered --mode proxy --block 256
.\out\wr\probes\stretch_probe.exe --measure-alignment --engine prerendered --mode proxy --block 256 --project-bpm 127.3
.\out\wr\probes\stretch_probe.exe --measure-alignment --engine control_free_phase --mode realtime --block 256
.\out\wr\probes\stretch_probe.exe --measure-prerender

# A sonda sai com erro quando a medida reprova. Para só coletar os dados, acrescente --allow-fail.

# 3. Medição em tempo real (com a máquina livre, fora do ctest)
.\out\wr\probes\stretch_probe.exe --measure-realtime --engine prerendered --mode proxy --block 256 --tracks 32 --separate-files --seconds 2.0
.\out\wr\probes\stretch_probe.exe --measure-realtime --engine signalsmith --mode realtime --block 256 --tracks 32 --seconds 2.0
.\out\wr\probes\stretch_probe.exe --measure-realtime --engine signalsmith --mode proxy --block 256 --tracks 32 --seconds 2.0

# 4. Build experimental com os 5 patches da feature/v3.6 em pasta separada
cmake -S . -B out/wr_v36 -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl -DDEEJAI_TRACKTION_EXPERIMENTAL_V36_PATCHES=ON
cmake --build out/wr_v36 --target stretch_probe --parallel 4
.\out\wr_v36\probes\stretch_probe.exe --measure-alignment --engine signalsmith --mode realtime --block 256
```

## O que não foi verificado

1. **Placa de som real (WASAPI exclusivo / ASIO):** todas as medições em tempo real usaram `HostedAudioDeviceInterface` ritmado por thread de alta prioridade, sem abrir hardware de áudio.
2. **Threads auxiliares do pool do Tracktion:** a instrumentação de `Observe.cpp` observa a thread que chama `processBlock`, não as threads trabalhadoras do `LockFreeMultiThreadedNodePlayer`. Por isso, em 32 faixas, alocações ocorridas dentro das threads trabalhadoras podem estar subestimadas (enquanto em 2 faixas a própria thread de áudio executa o `WaveNodeRealTime`, expondo as 5 alocações do SoundTouch).
3. **Compilação e execução em Linux (Clang):** não há Linux local nesta máquina; a verificação com Clang fica para a CI.
4. **Pitch-shift diferente de 0 semitons (transposição de tom), warp markers e mudança de BPM do projeto ao vivo:** medimos apenas time-stretch com 0 semitons e BPM do projeto fixo durante cada medição. As opções do Tracktion foram medidas só a 120 BPM. A preparação feita por nós foi medida também a 127,3 e 128 BPM, e com músicas inteiras de 70 a 174 BPM levadas para 120.
5. **Editar o clipe exatamente sob o cursor de reprodução:** os testes de mover e dividir editaram clipes esticados fora do ponto tocado enquanto outros clipes esticados tocavam.
6. **Rubber Band:** não está na árvore e não foi compilado nem medido.
7. **Músicas reais (comerciais ou gravações acústicas):** usamos apenas sinais sintéticos gerados por código (regra 8 do `AGENTS.md`).
