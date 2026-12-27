# 0015. Como rodar o Demucs para separar stems no app

- Estado: Proposta
- Data: 2026-12-27

## Contexto

A fase 3B entrega separação em 4 stems (`vocals`, `drums`, `bass`, `other` — RF-21), sugestão e prévia de mashups (RF-40), troca por stems (RF-20) e citações de voz/instrumental no chat (RF-29). O dono do projeto já decidiu usar **Demucs** (sem Spleeter e sem Whisper, decisão 14 de [engenharia.md](../engenharia.md)), rodando localmente, fora da thread de áudio, em Windows e Linux, sem exigir que a pessoa instale ferramentas à mão.

O projeto é público sob **AGPLv3** e exige que toda dependência seja compatível com essa licença (RNF-12). Além disso, o repositório já inclui **ONNX Runtime 1.32.0 CPU x64 (MIT)** e **FFTW 3.3.10 (GPL-2.0-or-later)** em `media/` ([ADR 0008](0008-analise-beat-this-e-libkeyfinder.md), [THIRD_PARTY.md](../../THIRD_PARTY.md)).

## Decisão (proposta)

1. **Runtime:** rodar o Demucs v4 (`htdemucs`, 4 stems) em um **processo auxiliar em C++20**, usando o **ONNX Runtime** já ligado ao projeto (CPU, até 4 threads em prioridade baixa) e fazendo STFT/iSTFT em C++ com a **FFTW** já ligada em `media/`. O app não embarca Python nem PyTorch.
2. **Isolamento e cancelamento:** rodar em processo separado (em vez de dentro do processo do app) isola o pico de memória e permite cancelar na hora encerrando o processo (Job Object no Windows e grupo de processos no Linux, mesmo mecanismo da ponte de agentes), sem risco de afetar a thread de áudio (RNF-02) nem deixar memória presa no processo principal.
3. **GPU opcional:** fora do caminho obrigatório da fase 3B. No teste de risco, o `DmlExecutionProvider` (DirectML) na RTX 3070 foi 6,5× mais rápido que a CPU, mas **corrompeu numericamente a saída do `htdemucs`**. Aceleração por GPU só entra depois de passar no mesmo teste de equivalência numérica contra a referência.
4. **Formato do cache de stems:** guardar os 4 stems em `stems/<sha256-do-wav>/` em **FLAC 16 bits** (~45 MB por música de 4 min, medido no teste de risco), gravados em arquivo temporário e publicados atomicamente. A pasta é cache derivado regerável: apagar e reabrir refaz sob demanda.
5. **Reprodução no motor (RNF-02 e RNF-03):** `Clip` ganha o campo opcional `stem` (`vocals`, `drums`, `bass`, `other`) e `pitchSemitones` (`[-2, +2]`). Um coordenador fora da thread de áudio (`ProjectStems`, no molde de `ProjectStretches`) resolve `(mediaId, stem, speed, pitchSemitones)` para arquivos comuns. O `PlaybackEngine` só recebe caminhos prontos na thread de mensagens (`apply()`), mantendo zero alocações na thread de áudio. Uma música separada em 4 stems usa 4 faixas; uma troca por stems usa 8 faixas simultâneas — bem abaixo das 32 faixas da RNF-03. Como os 4 stems são arquivos distintos, não disparam o defeito da #40 (várias faixas lendo o mesmo arquivo).
6. **Licença e distribuição dos pesos (ponto de bloqueio para o dono do projeto):** ver [Licença do código e dos pesos](#licença-do-código-e-dos-pesos). **Nenhum peso do Demucs é empacotado no repositório, na CI ou no instalador** sem decisão explícita do dono do projeto.

## Comparação das opções

Os dados abaixo separam explicitamente o que **verificamos**, o que **terceiros afirmam** e o que é **estimativa**.

| Critério | A. Processo auxiliar C++ + ONNX Runtime (recomendada) | B. C++ puro (`sevagh/demucs.cpp`, Eigen + ggml) | C. Processo Python + PyTorch (`demucs` oficial) |
| --- | --- | --- | --- |
| **Qualidade** | Equivalente ao PyTorch `htdemucs` (SDR 9,00 dB afirmado no [README oficial](https://github.com/facebookresearch/demucs#readme); equivalência medida no teste de risco: SNR 49,7–53,1 dB em bateria/baixo/outros) | Praticamente idêntica ao PyTorch, segundo o autor ([SDR_scores.md](https://github.com/sevagh/demucs.cpp/blob/main/.github/SDR_scores.md)) | Referência oficial (`htdemucs` 9,00 dB SDR; `htdemucs_ft` 9,20 dB SDR em ~4× o tempo, afirmado no [README oficial](https://github.com/facebookresearch/demucs#readme)) |
| **Tempo em CPU (4 min, 4 threads)** | **Medido (provisório, PC ocupado):** 109,1 s (arena ligada, carga 23%) a 162,7 s (sem arena, carga 81%) | **Não medido neste PC** (autor afirma ser mais lento que PyTorch por priorizar baixa memória, no [README](https://github.com/sevagh/demucs.cpp#readme)) | **Medido (provisório, PC ocupado):** 124,7 s (carga 44%) |
| **Pico de memória** | **Medido no script Python+ORT:** 5.858 MB (arena ligada) e **3.520 MB** (sem arena; fim 883 MB). Em C++ puro sem PyTorch para STFT, **estimativa:** ~1,5–2,5 GB (a medir na F3B-04) | Projetado para pouca memória (celular/WASM < 4 GB, afirmado no [PERFORMANCE.md](https://github.com/sevagh/demucs.cpp/blob/main/.github/PERFORMANCE.md)) | **Medido:** 1.718 MB (fim 1.624 MB) |
| **Download adicional (runtime + pesos)** | Runtime: **0 MB** (ONNX Runtime 1.32.0 já está em `media/`). Pesos FP32 `.onnx`: **174,3 MB** (medido) | Runtime: pequeno (Eigen header-only + OpenBLAS). Pesos `.ggml`: ~84–170 MB (estimativa a partir do checkpoint FP16/FP32) | `python-build-standalone` ~25–90 MB + `torch==2.5.1+cpu` **205,4 MB** (medido no pip) + pesos `.th` **84,1 MB** (medido). Em disco: **~1,66 GB** no venv medido |
| **GPU opcional** | Sim (DirectML no Windows, CUDA/ROCm no Linux), mas DirectML **falhou numericamente** no teste de risco; requer validação por provedor | Não (autor limita a CPU; [PERFORMANCE.md](https://github.com/sevagh/demucs.cpp/blob/main/.github/PERFORMANCE.md)) | Sim (CUDA), mas o wheel CUDA do PyTorch passa de 2,5 GB só de download |
| **Windows e Linux** | Sim, mesmo binário C++ e port vcpkg de ONNX Runtime já testados nos dois sistemas | Sim (C++17 + Eigen + OpenBLAS), mas exige novo port/build de BLAS no Windows/MSVC | Possível com Python embarcado, mas empacotar e atualizar ambiente Python + wheels nativos nos dois SOs é frágil |
| **Manutenção** | Baixa: código pequeno de STFT/iSTFT + sessão ORT (mesmo padrão de `media/BeatAnalysis.cpp`). Referência ativa em [`sevagh/demucs.onnx`](https://github.com/sevagh/demucs.onnx) (commit recente em 13/12/2026, verificado via API) | Média: reimplementação manual de todas as camadas da rede; mantida por um autor ([`sevagh/demucs.cpp`](https://github.com/sevagh/demucs.cpp), commit em 06/11/2026, verificado via API) | Alta: `facebookresearch/demucs` está arquivado desde 24/04/2024 ([fork ativo `adefossez/demucs`](https://github.com/adefossez/demucs), commit em 26/10/2026); quebras frequentes entre versões de `torch`/`torchaudio` |
| **Licença do código** | ONNX Runtime: **MIT** ([LICENSE](https://github.com/microsoft/onnxruntime/blob/v1.32.0/LICENSE)); FFTW: **GPL-2.0-or-later**; Demucs: **MIT** ([LICENSE](https://github.com/facebookresearch/demucs/blob/main/LICENSE)) | `demucs.cpp`: **MIT**; Eigen: **MPL-2.0**; OpenBLAS: **BSD-3-Clause** (todas compatíveis com AGPLv3) | Python: **PSF**; PyTorch: **BSD-3-Clause**; Demucs: **MIT** (todas compatíveis com AGPLv3) |
| **Licença dos pesos** | **Mesma restrição em todas as opções** (ver seção abaixo) | **Mesma restrição** | **Mesma restrição** |

## Licença do código e dos pesos

Verificado diretamente no repositório oficial via API do GitHub em 27/12/2026:

- **Código do Demucs:** licença **MIT** ([`facebookresearch/demucs/LICENSE`](https://github.com/facebookresearch/demucs/blob/main/LICENSE), arquivado em 24/04/2024; fork mantido pelo autor em [`adefossez/demucs`](https://github.com/adefossez/demucs), também MIT). Totalmente compatível com AGPLv3.
- **Pesos pré-treinados (`htdemucs`, `htdemucs_ft`, `htdemucs_6s`):** o autor principal (Alexandre Défossez) declarou explicitamente que **os pesos não são cobertos pela licença MIT** e são fornecidos apenas para uso pessoal / científico, pois o treinamento inclui o conjunto **MUSDB18-HQ**, restrito a pesquisa:
  - [Issue #327 (comentário do autor)](https://github.com/facebookresearch/demucs/issues/327#issuecomment-1134828611): *"The model weights are not covered by the MIT license, and are provided only for scientific purposes."*
  - [Issue #384 (comentário do autor)](https://github.com/facebookresearch/demucs/issues/384#issuecomment-1262197483): *"The weights themselves are however just a research artefacts and provided only for personal / research usage. The issue is that the licence of MusDB dataset is only for research purpose."*

**O que isso permite em um app público AGPLv3:**

- A AGPLv3 garante a qualquer pessoa que receba o app o direito de usar e redistribuir inclusive comercialmente. Empacotar ou hospedar pesos restritos a uso pessoal/pesquisa dentro do repositório ou nas releases do deejAi violaria a compatibilidade exigida pela RNF-12.
- **Formato de arquivo:** o checkpoint oficial (`955717e8-8726e21a.th`) usa formato `pickle` do PyTorch (que pode executar código ao carregar, embora da URL oficial da Meta). O formato `.onnx` é apenas grafo + tensores (não executa código arbitrário), porém redistribuir um `.onnx` convertido a partir dos pesos oficiais continua carregando a mesma restrição de origem dos pesos.

**Opções para decisão do dono do projeto (antes da F3B-04):**

1. **Pesos fornecidos pela pessoa (recomendada para manter Demucs sem risco no repositório público):** o app entrega o motor de separação (MIT/AGPLv3), mas **não** inclui nem hospeda pesos do Demucs. O recurso de stems fica desligado até a pessoa apontar um arquivo `.onnx` local (ou confirmar o uso pessoal no fluxo de importação).
2. **Trocar os pesos/modelo** por uma rede compatível com ONNX Runtime cujos pesos tenham licença aberta comprovadamente compatível com AGPLv3 (por exemplo, avaliar modelos com pesos MIT/Apache-2.0 treinados sem datasets restritos, como `SubRoformer` citado na #149 — ainda não verificado).
3. **Baixar pesos oficiais sob demanda com aviso de uso pessoal/pesquisa:** reduz atrito para o usuário, mas exigiria ou hospedar um `.onnx` derivado (risco jurídico) ou converter `.th` no PC do usuário (o que traria Python de volta).

## Teste de risco executado em 27/12/2026

Executado em ambiente isolado em `D:\deejAi-build\3b-teste\` (sem alterar o repositório nem instalar nada no sistema).

- **Máquina:** AMD Ryzen 7 3800X (8 núcleos / 16 threads), 32 GB RAM, NVIDIA GeForce RTX 3070 (8 GB VRAM, driver 621.47), Windows x64.
- **Limites:** máximo de 4 threads (`OMP_NUM_THREADS=4`, `intra_op_num_threads=4`). Outros builds rodavam na máquina; **todos os tempos são provisórios**.
- **Áudio de teste:** duas faixas estéreo de 4 minutos (240,0 s, 44,1 kHz) 100% geradas por código (`generate_audio.py`), com bateria, baixo, acordes e melodia vocal por formantes: Faixa A (120 BPM, Lá menor) e Faixa B (126 BPM, Si menor — +5% tempo, +2 semitons). Nenhum áudio comercial nem do dono do projeto foi usado.
- **Pesos e hashes verificados:**
  - PyTorch oficial (`demucs==4.0.1`, URL oficial `dl.fbaipublicfiles.com/demucs/hybrid_transformer/955717e8-8726e21a.th`, formato pickle FP16): **84.141.911 bytes (84,1 MB)**, SHA-256 `8726e21a993978c7ba086d3872e7608d7d5bfca646ca4aca459ffda844faa8b4`.
  - ONNX exportado (`htdemucs.onnx`, opset 17, núcleo sem STFT/iSTFT, FP32, com `torch.backends.mha.set_fastpath_enabled(False)`): **174.268.122 bytes (174,3 MB)**, SHA-256 `b310f6d0c77cdf11e885d1976e0b3f886cbf258cba1be3cad1e50fb19a197243`.

### Desempenho e memória (4 min de música, `htdemucs`, `shifts=0`, `overlap=0.25`)

| Backend | Tempo (provisório) | Fator tempo real | Pico RSS | RSS final | Carga CPU antes / depois | Observação |
| --- | --- | --- | --- | --- | --- | --- |
| PyTorch CPU 2.5.1+cpu (referência) | 124,74 s | 0,520× | 1.717,7 MB | 1.623,7 MB | 43,7% / 28,0% | Referência oficial |
| ONNX Runtime CPU 1.20.1 (arena ligada) | 109,05 s | 0,454× | 5.858,0 MB | 693,1 MB | 23,4% / 5,8% | Mais rápido que PyTorch, mas pico alto com arena |
| ONNX Runtime CPU 1.20.1 (sem arena) | 162,74 s (A) / 167,75 s (B) | 0,678× / 0,699× | **3.519,5 MB** (A) / 3.527,5 MB (B) | 883,2 MB | 80,9% / 54,1% (A) · 50,6% / 46,8% (B) | Desligar arena economizou ~2,3 GB; PC muito ocupado na medição |
| ONNX Runtime DirectML GPU (RTX 3070) | 16,75 s | 0,070× | 1.672,6 MB | 1.441,4 MB | 17,5% / 36,5% | **Reprovado:** explosão numérica na saída (ver abaixo) |

### Equivalência numérica contra PyTorch CPU

| Comparação | Stem | `max_abs_diff` | RMSE | SNR (dB) |
| --- | --- | --- | --- | --- |
| ONNX CPU vs PyTorch CPU | `drums` | 0,035515 | 0,000292 | **49,74 dB** |
| ONNX CPU vs PyTorch CPU | `bass` | 0,036664 | 0,000280 | **50,85 dB** |
| ONNX CPU vs PyTorch CPU | `other` | 0,017020 | 0,000214 | **53,07 dB** |
| ONNX CPU vs PyTorch CPU | `vocals` | 0,001890 | 0,000036 | 12,99 dB* |
| ONNX DirectML vs PyTorch CPU | todos | 3.708 a 101.104 | 565 a 16.293 | **−75 a −160 dB** (corrompido) |

*\*Em `vocals`, o RMSE foi minúsculo (`3,6e-5`), mas o SNR parece baixo porque o modelo colocou pouca energia da voz sintética no stem `vocals`. A diferença residual de ~0,035 nos outros stems vem do preenchimento do último segmento no script de teste frente ao `TensorChunk.padded` do Demucs.*

### Uso de disco medido

| Item | Tamanho medido |
| --- | --- |
| Pesos PyTorch `955717e8-8726e21a.th` (FP16) | 84,1 MB |
| Pesos ONNX `htdemucs.onnx` (FP32) | 174,3 MB |
| Runtime ONNX (já presente no app em `media/`) | **0 MB extras** (no venv de teste: 22,8 MB wheel / 66,6 MB instalado) |
| Ambiente Python + PyTorch CPU (`venv` de teste) | **1.657,8 MB** (só `torch`: 1.183,2 MB instalado; wheel 205,4 MB) |
| 4 stems de 4 min em WAV float32 (44,1 kHz) | 338,7 MB (estimativa a 48 kHz: ~368,6 MB) |
| 4 stems de 4 min em WAV int16 (44,1 kHz) | 169,3 MB |
| 4 stems de 4 min em FLAC 24 bits (44,1 kHz) | 126,2 MB |
| **4 stems de 4 min em FLAC 16 bits (44,1 kHz)** | **45,2 MB** (recomendado para `stems/`) |

### Repetição e escuta

- **Comando único para repetir com o PC livre:** `D:\deejAi-build\3b-teste\repetir_medicao.cmd`
- **Áudio para escuta (stems separados + mashup montado por script):** `D:\deejAi-build\3b-teste\out\mashup_A_vocals_over_B_beat.wav` (30,49 s: voz separada da Faixa A ajustada de 120 BPM Lá menor para 126 BPM Si menor sobre bateria+baixo+outros separados da Faixa B), além dos stems individuais em `D:\deejAi-build\3b-teste\out\stems_a_onnx_cpu\` e `stems_b_onnx_cpu\`. Como o áudio é sintético (não há par livre com voz cantada real baixado neste teste), a percepção de qualidade vocal real ainda depende da escuta do dono do projeto na F3B-06.

## Como o cache, o cancelamento e o motor funcionam juntos

- **Onde ficam os pesos:** fora do repositório; em `<dados-do-app>/models/` (ou caminho escolhido pelo usuário), conferidos por SHA-256 antes de abrir a sessão ONNX (mesmo padrão de `media/BeatAnalysis.cpp`).
- **Onde ficam os stems:** em `stems/<sha256-do-wav>/` dentro da pasta do projeto (como prevê [engenharia.md](../engenharia.md)), com 4 arquivos FLAC 16 bits (~45 MB por música) e um manifesto pequeno com versão do modelo e soma de verificação. Limite configurável (sugestão: 4 GB por projeto ou limpeza LRU como em `StretchCache`).
- **Cancelamento:** o processo auxiliar reporta progresso por segmento via stdout; cancelar envia sinal de parada e encerra a árvore do processo (Job Object no Windows / grupo no Linux), apagando a pasta temporária do trabalho sem deixar restos.
- **Tempo de espera na Sala:** 2 a 3 minutos em CPU é longo demais para a troca imediata de uma música recém-adicionada. Por isso, a separação roda sob demanda (ao pedir mashup ou escolher troca por stems) e em segundo plano; se os stems não ficarem prontos a tempo de uma troca na Sala, o app cai para troca de graves sem silêncio (RNF-13).

## O que derrubaria esta recomendação

1. **Bloqueio jurídico dos pesos:** se o dono do projeto decidir não aceitar o modelo "pesos fornecidos pelo usuário" nem o risco dos pesos do Demucs, será preciso trocar o modelo de separação (mantendo o mesmo processo auxiliar ONNX Runtime, desde que a arquitetura substituta exporte para ONNX).
2. **Memória em C++ acima do aceitável:** se o processo auxiliar C++ com `DisableCpuMemArena()` ainda passar de ~2,5 GB de pico em PC de 16 GB, será preciso reduzir o tamanho do segmento ou avaliar quantização/FP16.
3. **Qualidade em voz real:** se `htdemucs` base deixar vazamento demais nas músicas do dono do projeto na F3B-06, será preciso suportar `htdemucs_ft` (4 modelos, ~4× o tempo e ~4× o tamanho em disco) como modo "alta qualidade".
4. **Incompatibilidade de operadores na versão 1.32.0 do ONNX Runtime:** o teste de risco usou ONNX Runtime 1.20.1 no Python; a F3B-04 deve validar o mesmo `.onnx` (opset 17) diretamente na versão 1.32.0 já ligada em `media/`.

## Consequências

- O instalador do app não cresce com Python nem PyTorch (economia de ~1,66 GB em disco) e reaproveita ONNX Runtime e FFTW já mantidos no repositório.
- O código de separação em C++ precisa implementar o pré/pós-processamento STFT/iSTFT + `complex-as-channels` (~200–300 linhas com FFTW, testáveis contra os vetores de referência do teste de risco).
- GPU fica desligada por padrão até que um provedor (DirectML corrigido ou CUDA/ROCm opcional) passe na equivalência numérica.
- O início da F3B-04 depende da decisão do dono do projeto sobre a licença e entrega dos pesos.
