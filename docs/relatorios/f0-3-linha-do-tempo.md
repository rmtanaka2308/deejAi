# Relatório F0-3: teste de risco da linha do tempo no WebView

- **Data:** 2026-12-19
- **Tarefa / Issue:** F0-3 (#6) — Requisitos RF-03 e RNF-03
- **Decisão relacionada:** [ADR 0002 — Interface em React dentro do WebView](../adr/0002-react-no-webview.md)
- **Dados brutos:** [f0-3-1280x720.json](dados/f0-3-1280x720.json) e [f0-3-maximized.json](dados/f0-3-maximized.json)

## Resposta direta

**Sim, com folga.** Uma linha do tempo em `<canvas>` 2D dentro do WebView2 real do `deejAi` (compilado em Release), com **32 faixas**, **500 clipes** com formas de onda diferentes e níveis de detalhe pré-calculados, **manteve uma cadência compatível com os 180 Hz do monitor** durante rolagem, zoom contínuo no cursor, projeto inteiro visível, caso aproximado e carga de áudio simulada simultânea.

- **100% dos quadros** ficaram abaixo de **16,7 ms** em todos os cenários otimizados (tanto em `1280×720` quanto **maximizada** em `1920×1009`).
- **Nenhum intervalo acima do limite**, nem para a taxa real do monitor (**180 Hz**, limite de 8,33 ms) nem para 60 Hz (limite de 25 ms) — somando **10.641 quadros medidos** nos cenários principais.
- O **custo de desenho na CPU** ficou entre **0,6 ms e 2,9 ms** (mediana) e no máximo **4,2 ms** no pior quadro entre todos os cenários principais.
- O **cenário de controle propositalmente pesado** (mesmas 32 faixas e 500 clipes, mas sem recorte do visível, sem níveis de detalhe da onda e com sombra em todos os clipes) foi **reprovado pelo mesmo critério**, com apenas **15,32%** (`1280×720`) e **2,72%** (`maximizada`) dos quadros abaixo de 16,7 ms. Isso comprova que o teste mede gargalos reais de renderização.

**Recomendação:** manter React + `<canvas>` no WebView2 (ADR 0002) e seguir para o restante da fase 0 e fase 1, preservando as técnicas usadas aqui (React fora do loop de desenho, recorte vertical e horizontal, pirâmide de picos da forma de onda e respeito ao `devicePixelRatio`).

## Ambiente de medição

| Item | Valor medido |
| --- | --- |
| Sistema operacional | Windows 11 |
| CPU | AMD Ryzen 7 3800X 8-Core Processor (16 threads lógicos) |
| GPU | NVIDIA GeForce RTX 3070 |
| Monitor | 1920 × 1080 @ **180 Hz** |
| Escala / DPI | 1,0 (96 DPI, `devicePixelRatio = 1`) |
| WebView2 Runtime | `159.0.4402.55` (Chromium/Edge `159.0.0.0`) |
| Compilação | Release (`build.cmd release`, MSVC 19.44.35230.0) |
| Janela normal (`1280×720`) | Área cliente `1280 × 720` (`outer 1280 × 720`) |
| Janela maximizada | Área cliente `1920 × 1009` (`outer 1920 × 1009`) |
| Execuções por cenário | 5 (após aquecimento descartado) |
| Duração total de cada bateria | `42,5 s` (`1280×720`) e `42,8 s` (`maximizada`) |

## Método e critério de aprovação

O modo `--timeline-benchmark` foi adicionado ao próprio executável do `deejAi` (não aparece no uso normal do app). Desde a issue #52, ele é um programa separado, o `deejAi-benchmark`. Ele:

1. Gera um conjunto determinístico de **32 faixas** (altura compacta de 52 px e cabeçalho de 300 px, cores e proporções baseadas na proposta C) e **500 clipes** não sobrepostos ao longo de **128 compassos (512 batidas, 4/4, 120 BPM)**, com IDs em UUID v4.
2. Gera uma forma de onda sintética diferente por clipe (`4.096` amostras) e pré-calcula uma pirâmide de picos (mínimo e máximo) em 4 níveis de detalhe (`4`, `16`, `64` e `256` amostras por bloco). Tempo de geração na inicialização: ~192–196 ms (feito uma única vez antes da medição).
3. Executa um aquecimento global descartado (`600 ms` após 12 quadros iniciais) e um aquecimento curto antes de cada execução (`180–220 ms`, `120 ms` no controle).
4. Mede dois tempos por quadro, com React fora do ciclo de animação (`requestAnimationFrame` direto no canvas):
   - **Intervalo entre quadros (`frameIntervalMs`)**: diferença entre carimbos de tempo consecutivos do `requestAnimationFrame`. Mede a cadência em que o WebView pede quadros, não a chegada de cada imagem à tela.
   - **Custo de desenho na CPU (`drawCostMs`)**: tempo medido com `performance.now()` ao redor da chamada de desenho no `<canvas>`.
5. Verifica visibilidade e foco no início e no fim de cada execução; uma troca rápida entre as duas leituras não seria percebida (`document.visibilityState`, `document.hasFocus()` e, via Win32, `IsWindowVisible`, `!IsIconic`, `GetForegroundWindow` incluindo janelas filhas do WebView2).
6. No cenário **`audio-load`**, aciona **4 threads C++ de alta prioridade** (sem alocação de memória no loop) simulando um motor de áudio em tempo real: 32 faixas × 4 filtros biquad × 10 passadas por bloco de 128 amostras a 48 kHz (orçamento de `2,667 ms` por bloco).

### Por que o critério diferencia 60 Hz e monitores mais rápidos

Em uma tela de 60 Hz, a sincronização vertical (`vsync`) entrega quadros normais em torno de `16,67 ms`, mas pequenas variações fazem alguns quadros saudáveis medirem `16,71 ms`. Comparar estritamente com `< 16,7 ms` reprovaria por arredondamento mesmo sem nenhum travamento.

Por isso, o critério único (aplicado a todos os cenários, **incluindo o controle pesado**) é:

- Se o monitor for próximo de 60 Hz (intervalo de 15 a 17,5 ms), o prazo de quadro é **`1,5 × intervalo do monitor`** (`25,0 ms` em 60 Hz), que tolera o arredondamento do vsync mas reprova qualquer quadro perdido (`~33,3 ms`).
- Se o monitor for mais rápido (ex.: **180 Hz**, `5,56 ms`), o prazo permanece exatamente na meta original de **`16,667 ms`**, porque quadros normais ficam bem abaixo desse valor.
- Se o monitor for mais lento que isso (ex.: 30 Hz), o resultado é **inconclusivo** e não passa, porque a tela não consegue mostrar a meta.
- Em qualquer monitor, exige-se **≥ 95% dos quadros dentro do prazo** **E** **≥ 95% dos custos de desenho na CPU abaixo de 16,7 ms**.
- Nas tabelas abaixo também constam o **valor bruto da meta original** (`< 16,7 ms` e `<= 16,7 ms`) e a contagem de **intervalos acima do limite** de **180 Hz** (`> 8,33 ms`) e de **60 Hz** (`> 25,0 ms`). Um intervalo muito longo conta uma vez só, mesmo que caibam vários quadros nele.

## Resultados — janela `1280 × 720`

| Cenário | Quadros | Intervalo p50 / p95 / p99 / máx (ms) | Desenho CPU p50 / p95 / p99 / máx (ms) | Bruto `< 16,7` / `<= 16,7` ms | Desenho `< 16,7` ms | Acima de 8,33 ms (180 Hz) | Acima de 25 ms (60 Hz) | Clipes vis. / des. | Pontos onda/q | Resultado |
| --- | ---: | --- | --- | --- | ---: | ---: | ---: | --- | ---: | --- |
| `scroll` | 1.082 | 5,6 / 5,6 / 5,7 / 5,7 | 1,0 / 1,3 / 1,5 / 1,8 | 100% / 100% | 100% | 0 (0%) | 0 (0%) | 26,6 / 26,6 | 17.822 | **Aprovado** |
| `zoom-cursor` | 1.081 | 5,6 / 5,6 / 5,7 / 5,7 | 1,1 / 1,8 / 2,0 / 2,7 | 100% / 100% | 100% | 0 (0%) | 0 (0%) | 72,8 / 72,8 | 19.005 | **Aprovado** |
| `fit-all` | 904 | 5,6 / 5,6 / 5,7 / 5,9 | 1,6 / 1,9 / 2,3 / 2,9 | 100% / 100% | 100% | 0 (0%) | 0 (0%) | 221,2 / 221,2 | 17.979 | **Aprovado** |
| `zoomed-in` | 900 | 5,6 / 5,6 / 5,7 / 5,8 | 0,6 / 0,8 / 0,9 / 1,2 | 100% / 100% | 100% | 0 (0%) | 0 (0%) | 12,0 / 12,0 | 11.219 | **Aprovado** |
| `audio-load` | 1.352 | 5,6 / 5,6 / 5,7 / 5,8 | 1,2 / 1,9 / 2,2 / 2,8 | 100% / 100% | 100% | 0 (0%) | 0 (0%) | 74,0 / 74,0 | 17.482 | **Aprovado** |
| `control-heavy` | 235 | 22,2 / 55,5 / 61,1 / 77,7 | 10,3 / 11,4 / 14,2 / 15,8 | 15,32% / 35,74% | 100% | 234 (99,57%) | 77 (32,77%) | 101,4 / 500,0 | 512.000 | **Reprovado** |

- **Carga de áudio simulada (`audio-load`):** 4 threads, `12.765` blocos processados, **nenhum bloco levou mais de 2,667 ms de processamento**, média **`1,134 ms`** por bloco (`p95 = 1,327 ms`, máx `1,891 ms`) — **`42,52%`** de uso por thread.
- **Validade da janela:** `allRunsValid = true` — todas as 30 execuções estavam com a janela visível, não minimizada e em primeiro plano nas leituras do início e do fim. Uma primeira bateria nesse tamanho foi descartada porque a janela ficou em segundo plano em parte das execuções; os resultados dela eram equivalentes.

## Resultados — janela maximizada (`1920 × 1009`)

| Cenário | Quadros | Intervalo p50 / p95 / p99 / máx (ms) | Desenho CPU p50 / p95 / p99 / máx (ms) | Bruto `< 16,7` / `<= 16,7` ms | Desenho `< 16,7` ms | Acima de 8,33 ms (180 Hz) | Acima de 25 ms (60 Hz) | Clipes vis. / des. | Pontos onda/q | Resultado |
| --- | ---: | --- | --- | --- | ---: | ---: | ---: | --- | ---: | --- |
| `scroll` | 1.082 | 5,6 / 5,6 / 5,7 / 5,8 | 1,7 / 2,0 / 2,4 / 2,8 | 100% / 100% | 100% | 0 (0%) | 0 (0%) | 52,7 / 52,7 | 41.115 | **Aprovado** |
| `zoom-cursor` | 1.082 | 5,6 / 5,6 / 5,7 / 5,7 | 1,8 / 3,0 / 3,2 / 4,0 | 100% / 100% | 100% | 0 (0%) | 0 (0%) | 110,7 / 110,7 | 38.818 | **Aprovado** |
| `fit-all` | 902 | 5,6 / 5,6 / 5,7 / 5,7 | 2,9 / 3,2 / 3,7 / 4,2 | 100% / 100% | 100% | 0 (0%) | 0 (0%) | 307,8 / 307,8 | 40.862 | **Aprovado** |
| `zoomed-in` | 903 | 5,6 / 5,6 / 5,7 / 5,7 | 0,8 / 1,1 / 1,3 / 1,6 | 100% / 100% | 100% | 0 (0%) | 0 (0%) | 19,0 / 19,0 | 25.465 | **Aprovado** |
| `audio-load` | 1.353 | 5,6 / 5,6 / 5,7 / 6,0 | 1,9 / 3,0 / 3,2 / 4,2 | 100% / 100% | 100% | 0 (0%) | 0 (0%) | 114,6 / 114,6 | 40.167 | **Aprovado** |
| `control-heavy` | 184 | 27,7 / 72,2 / 77,8 / 94,6 | 10,2 / 11,0 / 11,5 / 12,0 | 2,72% / 6,52% | 100% | 184 (100%) | 99 (53,8%) | 140,7 / 500,0 | 512.000 | **Reprovado** |

- **Carga de áudio simulada (`audio-load`):** 4 threads, `12.795` blocos processados, **nenhum bloco levou mais de 2,667 ms de processamento**, média **`1,113 ms`** por bloco (`p95 = 1,257 ms`, máx `1,800 ms`) — **`41,74%`** de uso por thread.
- **Validade da janela:** `allRunsValid = true` — **todas as 30 execuções (6 cenários × 5)** estavam com a janela visível, maximizada, não minimizada e em primeiro plano nas leituras do início e do fim (`foreground = true` em 5/5 de cada cenário).

## O que o cenário de controle ensinou

No modo `maximizada`, o `control-heavy` teve custo de desenho JS na CPU de apenas `10,2 ms` (mediana) — ou seja, `100%` abaixo de `16,7 ms` — **mas** o intervalo real entre quadros disparou para **`27,7 ms` (p50) / `72,2 ms` (p95) / `94,6 ms` (máx)**, com **100% dos intervalos acima do limite de 180 Hz** e **53,8% acima do de 60 Hz**.

Isso mostra dois pontos práticos importantes:

1. Desligar recorte/níveis de detalhe e usar sombras (`shadowBlur`) derruba a cadência mesmo quando o JavaScript parece "rápido". A causa provável é a fila de desenho da GPU, mas este teste não a mede.
2. Medir **intervalo entre quadros e custo de desenho separados** é essencial; olhar só o tempo JS esconderia esse problema.

## Limites deste teste

- **Hardware forte:** foi medido apenas neste PC (Ryzen 7 3800X + RTX 3070, 1080p, escala 1,0). Em notebooks com GPU integrada, monitores 4K com `devicePixelRatio = 2` ou Linux (WebKitGTK), o custo por quadro será maior. Vale repetir a medição quando houver um segundo equipamento ou antes da saída da fase 1.
- **Dados sintéticos e sem IPC por quadro:** não há envio contínuo de eventos do motor de áudio pela ponte, nem DOM complexo de mixer/efeitos/chat da IA competindo por layout. O custo do canvas sozinho ficou muito baixo (≤ 4,2 ms), o que deixa boa margem, mas o uso real terá mais camadas.
- **Foco do documento (`document.hasFocus()`):** mesmo com a janela nativa em primeiro plano (`foreground = true` em 5/5 no modo maximizado), `document.hasFocus()` ficou `false` porque o aplicativo não força foco de teclado no documento do WebView2 ao abrir. Isso não limitou o `requestAnimationFrame` (cadência compatível com 180 Hz).
- **Versão medida:** os dados são de antes dos últimos ajustes da revisão, que mudaram só a validação (foco da janela, início da carga de áudio, monitor lento e tempo limite). O desenho e a coleta dos tempos são os mesmos.

## Como reproduzir

```powershell
.\build.cmd release
.\out\wr\app\deejai_benchmark_artefacts\Release\deejAi-benchmark.exe --size=1280x720 --runs=5 --output=docs\relatorios\dados\f0-3-1280x720.json
.\out\wr\app\deejai_benchmark_artefacts\Release\deejAi-benchmark.exe --size=maximized --runs=5 --output=docs\relatorios\dados\f0-3-maximized.json
```

O programa sai com código 0 só quando os cenários normais passam, o controle pesado reprova, a janela fica em primeiro plano em todas as leituras, a carga de áudio roda e o arquivo é gravado.

## Recomendação

Manter a decisão do [ADR 0002](../adr/0002-react-no-webview.md): **React para controles e painéis + `<canvas>` fora do loop de renderização do React para a linha do tempo**. Nas próximas etapas da linha do tempo editável (F1-11), preservar:

1. Separação entre lógica de coordenadas em batidas e desenho (`ui/timeline/timelineCoords.ts`).
2. Recorte vertical de faixas e horizontal de clipes (só desenhar o que está visível).
3. Pirâmide de picos pré-calculada por zoom (`ui/timeline/timelineModel.ts`).
4. Nenhum `shadowBlur` ou estado do React atualizado por quadro durante rolagem, zoom ou reprodução.
