# Plano da fase 3B: stems e mashups

- Estado: em andamento ([ADR 0015](adr/0015-stems-com-demucs.md) aceito em 27/12/2026: Demucs com download sob demanda, a opção 4)
- Data: 2026-12-27
- Issue mãe: #149
- [Plano de correções da Sala e do DJ automático](plano-dj-mashups.md) atualizado em 29/12/2026. A primeira entrega cobre a duplicação de mashups entre a música atual e a próxima.

**Entrega da fase ([engenharia.md](engenharia.md)):** o app sugere um par, e a voz de uma música toca sobre a batida de outra, no tempo e no tom.

**Requisitos cobertos:** RF-21 (separar em 4 stems), RF-40 (sugerir e montar mashups), troca por stems do RF-20, referências de voz/instrumental no chat (parte 3B do RF-29), ferramentas MCP correspondentes (RF-10), além do pitch-shift de até ±2 semitons e sugestão de transposição (RF-17 e RF-18, adiantados da fase 3A por decisão do dono do projeto em 25/12/2026).

**Prioridade de produto:** a Sala simples com 10 músicas já funciona, mas o diferencial do deejAi está nos mashups e no uso de stems. Por isso o plano começa por um **teste de risco** e chega **cedo** a uma primeira versão para o dono do projeto ouvir no app (voz de A sobre a base de B), antes de construir a recomendação completa, o chat avançado e a troca por stems.

**Quem escreve e revisa:** a coluna *Quem* é a sugestão inicial; a divisão real segue a cota de cada agente. O desenho (F3B-10) fica com o **Codex 6.3**, liberado de novo em 27/12/2026. A revisão independente segue [AGENTS.md](../AGENTS.md) (quem escreve não revisa).

**O que já pode começar sem esperar a decisão dos pesos:** **F3B-01**, **F3B-02**, **F3B-03** e **F3B-10** não dependem da escolha do modelo nem da licença dos pesos (marcadas com "Não" na coluna *Trava nos pesos?*). O contrato de stems (`F3B-03`) usa um separador falso determinístico, então também destrava a montagem do mashup (`F3B-06a`), a ligação ao app (`F3B-06b`) e a `F3B-05` antes da `F3B-04`.

## Escolhas técnicas da fase

| Tema | Escolha proposta | Por quê |
| --- | --- | --- |
| Separador de stems | Processo auxiliar C++20 com o ONNX Runtime já ligado ao projeto ([ADR 0015](adr/0015-stems-com-demucs.md)) | Evita embarcar Python/PyTorch (~1,66 GB em disco), reaproveita ONNX Runtime 1.32.0 (MIT) e FFTW já presentes em `media/`, e rodou mais rápido que PyTorch na CPU no teste de risco. Pesos do Demucs lidos do `.th` oficial, baixado sob demanda (opção 4 do ADR 0015) |
| Pitch-shift (±2 semitons) | Esticar com o Signalsmith Stretch e reamostrar com um filtro nosso, pré-renderizado no mesmo fluxo de `media/TimeStretch` ([ADR 0004](adr/0004-time-stretch-pre-renderizado.md)) | Usa o que já está no repositório (`deejai_signalsmith`, MIT) e evita qualquer trabalho na thread de áudio (RNF-02). O transpositor pronto da biblioteca (`setTransposeSemitones`) desafina o grave em até 0,58 semitom, medido na F3B-01 |
| Cache de stems | Pasta `stems/` com 4 arquivos FLAC 16 bits por música, indexados pelo SHA-256 do WAV importado | ~45 MB por música de 4 min em FLAC 16 bits, contra ~339 MB em WAV float32 (medido no teste de risco). Pode ser apagado e refeito |
| Reprodução de stems | Uma faixa e um clipe por música. O `Clip` ganha os campos opcionais `stemLevels` (volume de cada parte ao longo da música) e `pitchSemitones` (`[-2, +2]`), e o app prepara o arquivo antes de tocar. O mashup é um WAV importado como música ([ADR 0016](adr/0016-musica-com-partes-separadas.md)) | O motor toca arquivos comuns, sem caminho novo na thread de áudio (RNF-02) e sem gastar mais faixas (RNF-03) |
| Trabalhos longos | `StemJob` no `core/JobManager` ([ADR 0006](adr/0006-operacoes-longas-como-trabalhos.md)) | Confirma início em < 100 ms (RNF-05), mostra progresso por segmento e cancela limpando temporários |

## Etapa 0: teste de risco e decisões

| Tarefa | Entrega | Requisitos | Critério de aceite | Quem | Depende de | Trava nos pesos? | Thread de áudio? |
| --- | --- | --- | --- | --- | --- | --- | --- |
| F3B-00 | **Teste de risco da separação** e decisão do [ADR 0015](adr/0015-stems-com-demucs.md) | RF-21, RNF-12 | Separação em 4 stems medida neste PC (CPU 4 threads e GPU) comparando Demucs oficial (PyTorch) e ONNX Runtime em áudio sintético de 4 min e em músicas reais com voz cantada sob CC BY 3.0; equivalência numérica e métricas de separação/vazamento medidas; mashup real alinhado no primeiro tempo do compasso gerado para escuta. **Executado em 27/12/2026** (números no ADR 0015). **Ponto de decisão:** o dono do projeto ouve os exemplos e decide o caminho dos pesos antes da F3B-04 | Antigravity | – | – | Não |

## Etapa 1: primeira versão para ouvir cedo (voz de A sobre base de B)

Cada tarefa cabe em um PR de até ~800 linhas (com testes). Testes de aceite vêm antes do código.

| Tarefa | Entrega | Requisitos | Critério de aceite | Quem | Depende de | Trava nos pesos? | Thread de áudio? |
| --- | --- | --- | --- | --- | --- | --- | --- |
| F3B-01 | Pitch-shift (±2 semitons) em `media/TimeStretch` e `StretchCache` | RF-17, RNF-02 | `stretchWav` aceita `pitchSemitones` em `[-2, +2]`; senoide gerada transposta em +1, +2, −1 e −2 semitons bate na frequência esperada (tolerância escrita no teste) mantendo duração e alinhamento de batida (< 1 ms); chave do cache inclui o pitch só quando ele é diferente de 0, sem subir `kRules`, para não refazer o que já está preparado; memória em blocos permanece < 8 MB | Claude | – | **Não** | Não |
| F3B-02 | `pitchSemitones` no modelo, comando `set_clip_pitch`, contrato e sugestão de transposição | RF-17, RF-18, RF-07 | Campo opcional `pitchSemitones` em `Clip`, comando com validação `[-2, +2]`, desfazer/refazer, esquema JSON/TS e salvamento/abertura; função de compatibilidade Camelot devolve a transposição mínima em semitons (0, ±1, ±2) quando o par passa a combinar | Claude | F3B-01 | **Não** | Não |
| F3B-03 | Contrato de stems, cache em `stems/` e `StemJob` no `JobManager` | RF-21, RNF-05 | `StemJob` confirma início em < 100 ms, relata progresso monotônico, cancela sem deixar arquivos parciais e grava manifesto e 4 arquivos FLAC 16 bits atomicamente por SHA-256 do WAV; testado de ponta a ponta com separador falso determinístico | Antigravity | – | **Não** | Não |
| F3B-04 | Processo auxiliar C++ de separação (ONNX Runtime + STFT/iSTFT com FFTW + carga dos pesos aprovada no ADR 0015) | RF-21, RNF-05, RNF-12 | Processo separado em C++ roda o modelo aprovado (CPU, até 4 threads, baixa prioridade no Windows/Linux), cancela matando o processo limpo sem afetar o som do app, e passa no teste de equivalência contra a referência gravada no teste de risco; dependências e licenças registradas em `THIRD_PARTY.md` | Claude | F3B-00 (ADR 0015 aceito), F3B-03 | **Sim** | Não |
| F3B-05 | `Clip.stemLevels` e o arquivo preparado com as partes, em três PRs (a, b e c, no [ADR 0016](adr/0016-musica-com-partes-separadas.md)) | RF-21, RF-17, RNF-02 | Comando com desfazer, contrato e salvamento; projeto antigo abre igual; com tudo a 0 dB, o som é o do original; mudar a saída da música que toca não altera o que já se ouve; sem o arquivo pronto, a troca por stems toca o arquivo comum com um fade, nunca silêncio, inclusive quando a fila muda com a música tocando em outra velocidade ou tom (o comum é preparado primeiro e fica guardado); zero alocações novas na thread de áudio | Claude | F3B-02, F3B-03 | Não (usa o separador falso nos testes) | Não (mexe só em `audio/` na thread de mensagens) |
| F3B-06 | **Primeira versão para ouvir no app: mashup de um par**, em cinco PRs (de a a e, no [ADR 0016](adr/0016-musica-com-partes-separadas.md)) | RF-21, RF-40 | Na Sala (ação provisória), a pessoa escolhe música A (voz) e música B (base); o app avisa e baixa o modelo no primeiro uso, separa em segundo plano, alinha velocidade (até ±6% ou metade/dobro), primeiro tempo do compasso e tom (até ±2 semitons), e põe um mashup de 20–30 s no fim da fila, com desfazer em um passo (desde 31/12/2026, sempre entre as duas músicas). A prévia separada fica para a F3B-11. **Ponto de decisão: o dono do projeto ouve com músicas próprias, depois dos PRs a, b, c e d, e diz o que ajusta antes das etapas seguintes** | Antigravity | F3B-01, F3B-03, F3B-04, F3B-07a (#442) | **Sim** | Não |

## Etapa 2: sugestão de mashups, chat com stems e interface

| Tarefa | Entrega | Requisitos | Critério de aceite | Quem | Depende de | Trava nos pesos? | Thread de áudio? |
| --- | --- | --- | --- | --- | --- | --- | --- |
| F3B-07 | Sugestão automática de mashups e renderizador de prévia em `mix/` | RF-40 | Pré-seleção sem rede nem IA por BPM (incluindo metade/dobro) e Camelot (±2 semitons) em < 100 ms para 200 músicas; nos melhores pares, usa energia do stem de voz/base quando disponível; devolve lista ordenada com nota, motivo curto em português e intervalo de 20–30 s alinhado no primeiro tempo do compasso | Antigravity | F3B-03 | Não (usa stems falsos/reais) | Não |
| F3B-08 | Acordes por compasso (#137) para refinar mashups | RF-16, RF-40 | Calcula perfil harmônico por compasso usando os primeiros tempos e a FFTW já no projeto (sem supor 4/4), devolve "não tenho certeza" em trecho sem harmonia clara, entra no cache de análise dentro do RNF-08 e melhora o motivo da sugestão de mashup | Claude | F3B-07 | **Não** | Não |
| F3B-09 | Ferramentas MCP (`separate_stems`, `suggest_mashups`, `set_clip_pitch`, `check_key_compatibility`) e referências `@voz` / `@instrumental` no chat | RF-10, RF-29, RF-40, RNF-05 | Ferramentas expostas no servidor MCP com validação e rascunho ([ADR 0005](adr/0005-pedido-da-ia-em-rascunho.md), [ADR 0012](adr/0012-pedido-da-ia-com-musica-tocando.md)); no chat, citar voz ou instrumental envia `mediaId` + `stem` estruturados (nunca só nome) e a IA monta ou troca base/voz em um passo de desfazer. **`set_clip_pitch` só entra depois que o tom do clipe for ouvido** (o som vem em uma tarefa própria, entre a F3B-02 e a F3B-05) | Claude | F3B-07 e, para `set_clip_pitch`, o som do tom | Não | Não |
| F3B-10 | Desenho da interface de mashups e troca por stems | RF-20, RF-29, RF-40 | Protótipo no visual da proposta C (contraste AA): lista de sugestões com motivo, botão de prévia curta, troca de voz/base, estados de separação em andamento/erro/cancelar e opção de troca por stems no editor de transição. **Ponto de decisão: o dono do projeto aprova** | Claude | – | **Não** | Não |
| F3B-11 | Interface de mashups e referências de stems no chat | RF-29, RF-40 | Ver sugestões, ouvir prévia de 20–30 s sem travar o som, trocar a voz ou a base à mão (com desfazer), cancelar separação e citar `@voz`/`@instrumental` no chat; tudo funciona sem agente de IA | Antigravity | F3B-06, F3B-09, F3B-10 | **Sim** (depende da F3B-06) | Não |

## Etapa 3: troca por stems na Sala e saída da fase

| Tarefa | Entrega | Requisitos | Critério de aceite | Quem | Depende de | Trava nos pesos? | Thread de áudio? |
| --- | --- | --- | --- | --- | --- | --- | --- |
| F3B-12 | [ADR 0016](adr/0016-musica-com-partes-separadas.md) e a troca por stems montada em `room/` | RF-20, RF-37, RNF-13 | ADR aprovado antes do código; a música continua com uma faixa e um clipe; a Sala decide a tempo e cai para a troca de graves; desfazer, remoção, reordenação, salvamento e reabertura intactos | Claude | F3B-05, F3B-13a | Não | Não |
| F3B-13 | Troca por stems (`stemSwap`): o tipo no modelo e no contrato e a receita em `mix/` (13a, antes da F3B-12), e o editor de transição e o MCP (13b, depois dela) | RF-20, RF-10 | Receita aprovada no ADR 0016 (bateria → baixo e outros → voz); testada em renderização offline e enquanto toca, inclusive quando os stems não ficam prontos a tempo | Claude | 13a: F3B-05a; 13b: F3B-10, F3B-12 | **Sim** (testes reais) | Não |
| F3B-14 | Teste de saída da fase 3B e atualização de [engenharia.md](engenharia.md) | RF-20, RF-21, RF-29, RF-40, RNF-02, RNF-05 | Atualiza rótulos de fase de RF-17/18/20/29/40; roteiro ponta a ponta: separar 2 músicas em segundo plano com a Sala tocando (sem falha de áudio), aceitar uma sugestão de mashup (voz de A sobre base de B no tempo e no tom), fazer uma troca por stems e ajustar pelo chat com desfazer em um passo. **Ponto de decisão: o dono do projeto ouve e encerra a fase 3B** | Antigravity | Todas | **Sim** | Não |

## Ordem e paralelismo

No máximo três tarefas em paralelo, em áreas diferentes do código (`media/`, `core/`+`mix/`, `ui/`):

1. **Já liberadas (não dependem da decisão dos pesos):** em paralelo, **F3B-01** (`media/TimeStretch`), **F3B-03** (contrato/cache de stems) e **F3B-10** (desenho da interface). Logo depois de F3B-01: **F3B-02** (modelo/contrato de pitch).
2. **Decisão do dono do projeto no ADR 0015** (após ouvir os áudios reais da F3B-00).
3. Em paralelo: **F3B-04** (processo auxiliar ONNX) e **F3B-06a** e **F3B-06b** (montagem do mashup em `media/` e separação ligada ao app).
4. **F3B-06c** e **F3B-06d** (**primeira escuta no app: voz de A sobre base de B**) → **Ponto de decisão do dono do projeto**.
5. **F3B-06e** e **F3B-05**, em sequência no modelo e no contrato, com o resto da **F3B-07** (sugestão de mashups em `mix/`) em paralelo.
6. Em paralelo: **F3B-08** (acordes #137), **F3B-09** (MCP + referências `@voz`/`@instrumental`) e a troca por stems, na ordem **F3B-13a**, **F3B-12**, **F3B-13b**.
7. **F3B-11** (tela completa de mashups) → **F3B-14** (teste de saída e encerramento da fase 3B).

## O que fica fora da fase 3B

- **Linha do tempo editável, mixer completo e exportação (RF-03, RF-05, RF-08, RF-19):** ficam na fase 3A (Estúdio). Um mashup montado na 3B abre no Estúdio como uma música pronta. A receita guardada com ele permite separar voz e base em faixas depois.
- **Seções com nome (intro, verso, refrão — RF-16 parte 3A):** ficam na 3A. Na 3B, o alinhamento de mashups usa blocos de 16/32 batidas e a energia do stem de voz.
- **Separação em tempo real ou mudança de velocidade ao vivo (RF-34, RF-35):** ficam na fase 2 (Ao vivo). Na 3B toda separação e todo pitch/stretch rodam antes de tocar.
- **Correção manual de BPM, primeiro tempo e tom na tela:** continua planejada para a fase 2 (ou início da 3A, se o dono do projeto antecipar, conforme #149).
- **Letras sincronizadas via LRCLIB (#208):** recurso opcional que não depende de stems nem bloqueia a saída da 3B. Entra como tarefa independente se o dono do projeto quiser priorizar.
- **Trava de leitura do Tracktion para muitas faixas no mesmo arquivo (#40):** na 3B, cada música continua lendo um arquivo só. A #40 continua na 3A (ou entra antes se testes com vários clipes no mesmo stem dispararem alocações).
- **GPU obrigatória:** na 3B o caminho garantido é CPU via ONNX Runtime. Aceleração em GPU fica opcional e só entra após provar equivalência numérica (no teste de risco, DirectML falhou numericamente no `htdemucs`; ver ADR 0015).

## Pontos de decisão do dono do projeto

1. **Pesos e modelo (F3B-04):** decidido em 27/12/2026 — Demucs em CPU, com o `.th` oficial baixado sob demanda depois do aviso de uso pessoal. O SubRoformer fica guardado para o caso de o deejAi virar produto ([ADR 0015](adr/0015-stems-com-demucs.md)).
2. **Qualidade na primeira escuta (F3B-06) e desenho (F3B-10):** aprovar o protótipo da interface e, ao ouvir o primeiro mashup de músicas próprias na F3B-06, confirmar se o modelo padrão basta antes de construir a etapa 2.
3. **Receita da troca por stems e encerramento (F3B-12 / F3B-14):** o ADR 0016 foi aprovado em 27/12/2026; falta encerrar a fase 3B após ouvir o roteiro completo.
