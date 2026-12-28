# 0015. Como rodar o Demucs para separar stems no app

- Estado: Aceita
- Data: 2026-12-27

## Resposta do dono do projeto

Em 27/12/2026, depois de ouvir os dois modelos no mesmo trecho, o dono do projeto escolheu o **Demucs (`htdemucs`) com a opção 4** e aceitou este registro.

- **Qualidade:** a separação do Demucs agradou. No SubRoformer sobrou um pouco do instrumental na voz.
- **Pesos:** não entram no repositório, na CI nem no instalador. Na primeira separação, o app avisa que o modelo é só para uso pessoal e de pesquisa, e quem aceitar baixa o `.th` do endereço oficial.
- **Se o deejAi virar produto:** o **SubRoformer** fica guardado como alternativa, porque os pesos dele são publicados sob MIT. Antes de vender ou distribuir comercialmente, é preciso trocar o Demucs ou resolver a licença dos pesos. Na troca, rever o aviso dos autores do SubRoformer sobre os dados de treino, a exigência de placa de vídeo e o vazamento ouvido na voz. Os números e os arquivos exatos estão no mini-teste, mais abaixo.
- **Para a troca ser possível:** o separador fica isolado do resto do app, e nada fora dele pode depender do Demucs.

## Contexto

A fase 3B entrega separação em 4 stems (`vocals`, `drums`, `bass`, `other` — RF-21), sugestão e prévia de mashups (RF-40), troca por stems (RF-20) e citações de voz/instrumental no chat (RF-29). O dono do projeto já decidiu usar **Demucs** (sem Spleeter e sem Whisper, decisão 14 de [engenharia.md](../engenharia.md)), rodando localmente, fora da thread de áudio, em Windows e Linux, sem exigir que a pessoa instale ferramentas à mão.

O projeto é público sob **AGPLv3** e exige que toda dependência seja compatível com essa licença (RNF-12). Além disso, o repositório já inclui **ONNX Runtime 1.32.0 CPU x64 (MIT)** e **FFTW 3.3.10 (GPL-2.0-or-later)** em `media/` ([ADR 0008](0008-analise-beat-this-e-libkeyfinder.md), [THIRD_PARTY.md](../../THIRD_PARTY.md)).

## Decisão

1. **Runtime:** rodar o modelo de separação em um **processo auxiliar em C++20**, usando o **ONNX Runtime** já ligado ao projeto (CPU, até 4 threads em prioridade baixa) e fazendo STFT/iSTFT em C++ com a **FFTW** já ligada em `media/`. O app não embarca Python nem PyTorch.
2. **Isolamento e cancelamento:** rodar em processo separado isola o pico de memória e permite cancelar na hora encerrando a árvore de processos (Job Object no Windows e grupo de processos no Linux, mesmo mecanismo da ponte de agentes), sem afetar a thread de áudio (RNF-02) nem deixar memória presa no processo principal.
3. **GPU opcional:** fora do caminho obrigatório da fase 3B. No teste de risco, o `DmlExecutionProvider` (DirectML) na RTX 3070 foi 6,5× mais rápido que a CPU, mas **corrompeu numericamente a saída do `htdemucs`**. Aceleração por GPU só entra depois de passar na equivalência numérica contra a referência.
4. **Formato do cache de stems:** guardar os 4 stems em `stems/<sha256-do-wav>/` em **FLAC 16 bits** (~45 MB por música de 4 min, medido no teste de risco), gravados em arquivo temporário e publicados atomicamente. A pasta é cache derivado regerável: apagar e reabrir refaz sob demanda.
5. **Reprodução no motor (RNF-02 e RNF-03)** (substituído pelo [ADR 0016](0016-musica-com-partes-separadas.md))**:** `Clip` ganha os campos opcionais `stem` (`vocals`, `drums`, `bass`, `other`) e `pitchSemitones` (`[-2, +2]`). Um coordenador fora da thread de áudio (`ProjectStems`, no molde de `ProjectStretches`) resolve `(mediaId, stem, speed, pitchSemitones)` para arquivos comuns. O `PlaybackEngine` só recebe caminhos prontos na thread de mensagens (`apply()`), mantendo zero alocações na thread de áudio. Uma música separada em 4 stems usa 4 faixas; uma troca por stems usa 8 faixas simultâneas — bem abaixo das 32 faixas da RNF-03. Como os 4 stems são arquivos distintos, não disparam o defeito da #40 (várias faixas lendo o mesmo arquivo).
6. **Entrega dos pesos:** nenhum peso restrito do Demucs entra no repositório, na CI nem no instalador. O app faz o **download sob demanda do `.th` oficial, depois do aviso, e o lê com um leitor restrito em C++ (opção 4)** — ver [Licença dos pesos e alternativas](#licença-dos-pesos-e-alternativas).

**Nota de 28/12/2026 sobre o item 4 (#537):** quem só precisa de um trecho, como o mashup, espera a separação só dele. O trecho fica em uma pasta própria, `stems/<sha256-do-wav>-<início>-<fim>/`, com o início e o fim em amostras do WAV, no mesmo formato e dentro do mesmo limite. A pasta sem esses números continua sendo só da música inteira. Assim, um trecho nunca passa por ela, nem em uma versão anterior do app, que ignora o nome novo.

## Comparação dos runtimes (para Demucs `htdemucs`)

Os dados abaixo separam o que **verificamos**, o que **terceiros afirmam** e o que é **estimativa**.

| Critério | A. Processo auxiliar C++ + ONNX Runtime (recomendada) | B. C++ puro (`sevagh/demucs.cpp`, Eigen + ggml) | C. Processo Python + PyTorch (`demucs` oficial) |
| --- | --- | --- | --- |
| **Qualidade** | Equivalente ao PyTorch `htdemucs` (SDR 9,00 dB afirmado no [README oficial](https://github.com/facebookresearch/demucs#readme); equivalência medida no teste de risco: SNR 49,7–53,1 dB em bateria/baixo/outros) | Praticamente idêntica ao PyTorch, segundo o autor ([SDR_scores.md](https://github.com/sevagh/demucs.cpp/blob/main/.github/SDR_scores.md)) | Referência oficial (`htdemucs` 9,00 dB SDR; `htdemucs_ft` 9,20 dB SDR em ~4× o tempo, afirmado no [README oficial](https://github.com/facebookresearch/demucs#readme)) |
| **Tempo em CPU (4 min, 4 threads)** | **Medido (provisório, PC ocupado):** 109,1 s (arena ligada, carga 23%) a 162,7 s (sem arena, carga 81%); em 2 min de áudio real (carga 4–21%), 56,2–75,6 s (~112–151 s em 4 min) | **Não medido neste PC** (autor afirma ser mais lento que PyTorch por priorizar baixa memória, no [README](https://github.com/sevagh/demucs.cpp#readme)) | **Medido (provisório, PC ocupado):** 124,7 s (carga 44%) |
| **Pico de memória** | **Medido no script Python+ORT:** 5.858 MB (arena ligada) e **3.520 MB** (sem arena; fim 883 MB). Em C++ puro sem PyTorch para STFT, **estimativa:** ~1,5–2,5 GB (a medir na F3B-04) | Projetado para pouca memória (< 4 GB em celular/WASM, afirmado no [PERFORMANCE.md](https://github.com/sevagh/demucs.cpp/blob/main/.github/PERFORMANCE.md)) | **Medido:** 1.718 MB (fim 1.624 MB) |
| **Download adicional (runtime + pesos)** | Runtime: **0 MB** (ONNX Runtime 1.32.0 já está em `media/`). Pesos `.th` oficial: **84,1 MB** (FP16) ou `.onnx` FP32: **174,3 MB** (medidos) | Runtime pequeno (Eigen header-only + OpenBLAS). Pesos `.ggml`: ~84–170 MB (estimativa) | `python-build-standalone` ~25–90 MB + `torch==2.5.1+cpu` **205,4 MB** (medido no pip) + pesos `.th` **84,1 MB** (medido). Em disco: **~1,66 GB** no ambiente de teste |
| **GPU opcional** | Sim (DirectML no Windows, CUDA/ROCm no Linux), mas DirectML **falhou numericamente** no teste de risco; exige validação por provedor | Não (autor limita a CPU; [PERFORMANCE.md](https://github.com/sevagh/demucs.cpp/blob/main/.github/PERFORMANCE.md)) | Sim (CUDA), mas o wheel CUDA do PyTorch passa de 2,5 GB só de download |
| **Windows e Linux** | Sim, mesmo binário C++ e port vcpkg de ONNX Runtime já testados nos dois sistemas | Sim (C++17 + Eigen + OpenBLAS), mas exige novo port/build de BLAS no Windows/MSVC | Possível com Python embarcado, mas empacotar e atualizar ambiente Python + wheels nativos nos dois SOs é frágil |
| **Manutenção** | Baixa: código pequeno de STFT/iSTFT + sessão ORT (mesmo padrão de `media/BeatAnalysis.cpp`). Referência ativa em [`sevagh/demucs.onnx`](https://github.com/sevagh/demucs.onnx) (commit em 13/12/2026, verificado via API) | Média: reimplementação manual das camadas da rede; mantida por um autor ([`sevagh/demucs.cpp`](https://github.com/sevagh/demucs.cpp), commit em 06/11/2026, verificado via API) | Alta: `facebookresearch/demucs` arquivado em 24/04/2024 ([fork ativo `adefossez/demucs`](https://github.com/adefossez/demucs), commit em 26/10/2026); quebras frequentes entre versões de `torch`/`torchaudio` |
| **Licença do código** | ONNX Runtime: **MIT** ([LICENSE](https://github.com/microsoft/onnxruntime/blob/v1.32.0/LICENSE)); FFTW: **GPL-2.0-or-later**; Demucs: **MIT** ([LICENSE](https://github.com/facebookresearch/demucs/blob/main/LICENSE)) | `demucs.cpp`: **MIT**; Eigen: **MPL-2.0**; OpenBLAS: **BSD-3-Clause** | Python: **PSF**; PyTorch: **BSD-3-Clause**; Demucs: **MIT** |

## Licença dos pesos e alternativas

Verificado diretamente nos repositórios e cartões oficiais via API em 27/12/2026. Um repositório com código MIT **não** prova que os pesos pré-treinados sejam MIT.

### Comparação de modelos concretos (licença dos pesos, dados e viabilidade)

| Modelo | Licença dos **pesos** (com fonte) | Dados de treino | Stems e taxa | Qualidade declarada (MUSDB18-HQ SDR) | Tamanho | ONNX Runtime |
| --- | --- | --- | --- | --- | --- | --- |
| **Demucs v4 (`htdemucs`)** | **Não é MIT** — uso apenas pessoal/científico ([issue #327](https://github.com/facebookresearch/demucs/issues/327#issuecomment-1134828611), [issue #384](https://github.com/facebookresearch/demucs/issues/384#issuecomment-1262197483)) | MUSDB18-HQ + 800 faixas privadas | 4 stems, 44,1 kHz | 9,00 dB (média; `htdemucs_ft`: 9,20 dB) ([README](https://github.com/facebookresearch/demucs#readme)) | 84,1 MB (`.th` FP16) / 174,3 MB (`.onnx` FP32, medido) | **Sim** (exportado e validado neste teste de risco) |
| **SubRoformer** ([`ArchiMickey/SubRoformer`](https://huggingface.co/ArchiMickey/SubRoformer), commit `adb2424`) | **MIT declarada explicitamente para os pesos** no [cartão do Hugging Face](https://huggingface.co/ArchiMickey/SubRoformer) (cobre uso comercial, conversão e redistribuição em instaladores) | 100 faixas MUSDB18-HQ + 500 internas. **Aviso dos autores no próprio cartão:** MUSDB18-HQ tem termos acadêmicos/não comerciais | 4 stems, **48 kHz** | **11,59 dB** (Base) / **11,40 dB** (Perceptual; voz 12,64 dB) ([README](https://github.com/ArchiMickey/SubRoformer#readme)) | 207,3 MB (FP16 `safetensors`) / 391,7 MB (`.onnx` FP32, medido); há GGUF | **Sim** (opset 17 validado: 114,0 dB CPU e 110,6 dB DirectML; **porém inviável em CPU: 16,7×–43,5× tempo real**) |
| **SCNet** ([`starrytong/SCNet`](https://github.com/starrytong/SCNet)) | **Ambígua** — código MIT, mas o README não declara licença dos checkpoints hospedados no Google Drive | MUSDB18 / MUSDB18-HQ | 4 stems, 44,1 kHz | ~9,0 dB (base) / ~9,3–9,8 dB (large, afirmado no paper [arXiv:2401.13276](https://arxiv.org/abs/2401.13276)) | Não verificado (Google Drive) | **Não verificado** (exigiria exportação com STFT/iSTFT externos) |
| **Mel-Band-RoFormer / BS-RoFormer** (ex.: [`KimberleyJSN/melbandroformer`](https://huggingface.co/KimberleyJSN/melbandroformer)) | **Ambígua** — tag `license: mit` no Hugging Face, porém cartão quase vazio, sem declaração de proveniência nem dados de treino | Não documentado no cartão | Em geral 2 stems (voz/base) nos checkpoints mais comuns | Alta em voz (afirmado pela comunidade, sem ficha única) | ~200–900 MB conforme variante | **Não verificado** |
| **Open-Unmix (`umxl` / `umx` / `umxhq`)** ([`sigsep/open-unmix-pytorch`](https://github.com/sigsep/open-unmix-pytorch)) | **Incompatível / ambígua** — `umxl` é explicitamente **CC BY-NC-SA 4.0** no [README](https://github.com/sigsep/open-unmix-pytorch#readme); `umx`/`umxhq` treinados em MUSDB18 sem licença permissiva para os pesos | Privado (`umxl`) / MUSDB18 (`umx`/`umxhq`) | 4 stems, 44,1 kHz | 6,25–7,21 dB em voz (muito abaixo do Demucs) | ~140 MB (estimativa) | Possível, mas descartado por licença e qualidade |

**Resumo do cenário dos pesos:** praticamente todo modelo forte de separação musical usa MUSDB18-HQ no treino (inclusive Beat This! já traz aviso análogo sobre músicas com direitos autorais no treino, registrado no [ADR 0008](0008-analise-beat-this-e-libkeyfinder.md)). A diferença prática está na **licença declarada pelos autores para os pesos**: no Demucs ela é explicitamente restrita a uso pessoal/científico; no `SubRoformer` ela é explicitamente MIT (com aviso transparente sobre o dataset).

### Avaliação das opções de entrega dos pesos para quem nunca produziu música

Pedir para a pessoa "apontar um arquivo `.onnx` local" **não funciona sozinho** para o público iniciante do deejAi, porque ninguém fornece um `htdemucs.onnx` pronto e confiável. Restam três caminhos reais:

1. **Opção 4 — App não distribui pesos; baixa o `.th` oficial após aviso de uso pessoal e lê só os tensores em C++ (sem executar pickle):**
   - **Como funciona:** o app traz um grafo ONNX **sem pesos** (~algumas centenas de KB, gerado por nós a partir do código MIT do Demucs usando o formato padrão *External Data* do ONNX). Na primeira vez que a pessoa pedir stems, o app mostra um aviso claro de uso pessoal/pesquisa; ao aceitar, baixa `955717e8-8726e21a.th` direto do endereço oficial da Meta, confere o SHA-256, lê os tensores em C++ com um leitor restrito e grava o arquivo binário `htdemucs.data` localmente.
   - **Viabilidade técnica (verificada inspecionando `955717e8-8726e21a.th` sem executar pickle):** **sim, é viável.** O arquivo oficial é um ZIP padrão com 535 entradas: `archive/data.pkl` (75.153 bytes) e 533 arquivos binários FP16 (`archive/data/0`..`532`). O `data.pkl` usa apenas **29 opcodes** e **8 globais fixos** (`OrderedDict`, `HalfStorage`, `_rebuild_tensor_v2`, `HTDemucs`, `Fraction`, `numpy.dtype`, `numpy.scalar`, `_codecs.encode`). Um leitor restrito que só aceita essa lista fechada (sem executar nenhum código) extrai os 533 tensores com segurança e converte FP16→FP32 para o `htdemucs.data`.
   - **Custo de código (estimativa):** cerca de **400 a 600 linhas de C++** (leitor ZIP + interpretador fechado de 29 opcodes + conversão FP16→FP32 + testes unitários com arquivo corrompido/opcode proibido), sem Python e sem nova biblioteca pesada.
   - **Dúvidas técnicas restantes:** dependência da URL oficial `dl.fbaipublicfiles.com` continuar ativa (já que `facebookresearch/demucs` está arquivado); manter o grafo sem pesos alinhado ao hash fixado do `.th`; confirmar a carga via *External Data* no ONNX Runtime 1.32.0 em C++.
   - **Dúvidas jurídicas restantes (apontadas, não resolvidas):** o repositório e o instalador não redistribuem pesos nem derivados; porém, embutir no código AGPLv3 o link e o fluxo de download de pesos de uso pessoal/pesquisa ainda deixa em aberto se isso gera atrito para terceiros que usem o app comercialmente sob AGPLv3 (RNF-12).
2. **Adotar `SubRoformer` (pesos MIT, 48 kHz, 4 stems) exigindo GPU compatível:**
   - **Vantagem:** pesos com licença MIT explícita em formato `safetensors` (sem pickle), qualidade declarada superior (11,4 dB vs 9,0 dB), 48 kHz nativo, exportou limpo para ONNX (opset 17) e **rodou com equivalência exata na GPU DirectML** (110,6 dB SNR, **0,402 s por bloco de 2 s** = ~0,80× tempo real só na rede neural com `overlap=4`).
   - **Limitação medida no mini-teste (decisiva para CPU):** em **CPU (4 threads)**, o `SubRoformer` estourou largamente o teto de ~6× o tempo da música: **43,5× tempo real** no PyTorch (21,73 s por bloco de 2 s → ~2 h 54 min para 4 min) e **16,7× tempo real só na rede neural** no ONNX Runtime CPU (8,37 s por bloco → ~67 min para 4 min, antes do DSP). O pico de memória ficou baixo (1.589 MB). Sem GPU (ou uma arquitetura/quantização bem mais leve), não serve para separar em CPU comum.
3. **Empacotar os pesos do Demucs no instalador / releases:** **descartado** — contradiz diretamente a declaração do autor do Demucs e a RNF-12.

**Recomendação revista (critério: licença dos pesos primeiro, depois qualidade e tempo):**
- O `SubRoformer` vence em licença dos pesos (MIT), qualidade declarada e suporte a GPU DirectML, mas **perde em tempo de CPU** (16,7×–43,5× tempo real contra 0,60× do `htdemucs` na mesma máquina). Por isso, **não substitui a decisão 14 (Demucs) para uso geral em CPU**.
- Se o app precisar rodar bem **em qualquer PC só com CPU**, a recomendação é manter **Demucs v4 (`htdemucs`)** no processo auxiliar C++ com ONNX Runtime usando a **Opção 4** (aviso de uso pessoal + download oficial do `.th` + leitor restrito em C++ sem pickle + grafo ONNX sem pesos), ciente da dúvida jurídica apontada acima.
- Se o dono do projeto preferir **eliminar a restrição de licença dos pesos** mesmo restringindo stems a PCs com GPU compatível (DirectML no Windows / CUDA no Linux), o `SubRoformer` é viável (exigindo implementar o frontend DSP de subbandas em C++ com FFTW e exigindo aprovação do dono do projeto para substituir a decisão 14).

## Teste de risco executado em 27/12/2026

Executado em ambiente Python isolado fora do repositório (sem alterar código do app nem instalar pacotes no sistema).

- **Máquina:** AMD Ryzen 7 3800X (8 núcleos / 16 threads), 32 GB RAM, NVIDIA GeForce RTX 3070 (8 GB VRAM, driver 621.47), Windows x64.
- **Limites:** máximo de 4 threads (`OMP_NUM_THREADS=4`, `intra_op_num_threads=4`). Outros builds rodavam na máquina durante parte das medições; **todos os tempos são provisórios**. Um script de repetição ficou pronto fora do repositório para reexecutar quando o PC estiver livre.
- **Pesos e hashes verificados:**
  - PyTorch oficial (`demucs==4.0.1`, URL oficial `dl.fbaipublicfiles.com/demucs/hybrid_transformer/955717e8-8726e21a.th`, formato ZIP/pickle FP16): **84.141.911 bytes (84,1 MB)**, SHA-256 `8726e21a993978c7ba086d3872e7608d7d5bfca646ca4aca459ffda844faa8b4`.
  - ONNX exportado (`htdemucs.onnx`, opset 17, núcleo sem STFT/iSTFT, FP32, com `torch.backends.mha.set_fastpath_enabled(False)`): **174.268.122 bytes (174,3 MB)**, SHA-256 `b310f6d0c77cdf11e885d1976e0b3f886cbf258cba1be3cad1e50fb19a197243`.

### 1. Desempenho, memória e equivalência (4 min de áudio sintético, `htdemucs`, `shifts=0`, `overlap=0.25`)

| Backend | Tempo (provisório) | Fator tempo real | Pico RSS | RSS final | Carga CPU antes / depois | Observação |
| --- | --- | --- | --- | --- | --- | --- |
| PyTorch CPU 2.5.1+cpu (referência) | 124,74 s | 0,520× | 1.717,7 MB | 1.623,7 MB | 43,7% / 28,0% | Referência oficial |
| ONNX Runtime CPU 1.20.1 (arena ligada) | 109,05 s | 0,454× | 5.858,0 MB | 693,1 MB | 23,4% / 5,8% | Mais rápido que PyTorch, pico alto com arena |
| ONNX Runtime CPU 1.20.1 (sem arena) | 162,74 s (A) / 167,75 s (B) | 0,678× / 0,699× | **3.519,5 MB** (A) / 3.527,5 MB (B) | 883,2 MB | 80,9% / 54,1% (A) · 50,6% / 46,8% (B) | Desligar arena economizou ~2,3 GB; PC muito ocupado |
| ONNX Runtime DirectML GPU (RTX 3070) | 16,75 s | 0,070× | 1.672,6 MB | 1.441,4 MB | 17,5% / 36,5% | **Reprovado:** explosão numérica na saída |

| Comparação | Stem | `max_abs_diff` | RMSE | SNR (dB) |
| --- | --- | --- | --- | --- |
| ONNX CPU vs PyTorch CPU | `drums` | 0,035515 | 0,000292 | **49,74 dB** |
| ONNX CPU vs PyTorch CPU | `bass` | 0,036664 | 0,000280 | **50,85 dB** |
| ONNX CPU vs PyTorch CPU | `other` | 0,017020 | 0,000214 | **53,07 dB** |
| ONNX CPU vs PyTorch CPU | `vocals` | 0,001890 | 0,000036 | 12,99 dB* |
| ONNX DirectML vs PyTorch CPU | todos | 3.708 a 101.104 | 565 a 16.293 | **−75 a −160 dB** (corrompido) |

*\*Em áudio sintético, o modelo alocou pouca energia da voz sintética no stem `vocals`, reduzindo o SNR mesmo com erro absoluto mínimo (`RMSE 3,6e-5`). A diferença residual de ~0,035 nos demais stems vem do preenchimento do último segmento no script de teste frente ao `TensorChunk.padded` do Demucs.*

### 2. Separação com voz cantada real (4 músicas sob CC BY 3.0, ONNX CPU sem arena, 4 threads)

Quatro músicas com voz cantada real sob licença **CC BY 3.0** (permite obras derivadas e uso comercial com atribuição; sem NC nem ND) foram obtidas do ccMixter e separadas nos primeiros 120 s cada uma com `htdemucs.onnx` em CPU. Como não são gravações multipista com faixa de voz isolada de estúdio, não foi possível medir SDR contra voz de referência; as métricas abaixo mostram apenas o que é mensurável diretamente nos stems gerados (sem avaliação auditiva subjetiva):

| Faixa (autor, licença CC BY 3.0, BPM) | Tom estimado (Camelot) | Tempo (120 s, provisório) | Carga CPU antes/depois | SNR reconstrução | RMS `vocals` (dBFS) | Quadros com voz ativa (> −35 dBFS) | Contraste voz ativa vs quieta | Correlação voz × base (300–3400 Hz) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| *Trancemutate* (Rataxes, 124 BPM) | Lá maior (11B) | 59,44 s | 4,3% / 17,9% | 38,02 dB | −29,76 | 33,3% | 48,30 dB | 0,0383 |
| *Perspectives* (7OOP3D, 118 BPM) | Fá maior (7B) | 75,59 s | 21,4% / 53,1% | 33,51 dB | −29,63 | **52,5%** | 47,10 dB | 0,1231 |
| *World Below the Brine* (Mana Junkie, 120 BPM) | Sol menor (6A) | 56,22 s | 20,6% / 13,2% | 29,37 dB | **−25,25** | 33,3% | 51,87 dB | 0,0901 |
| *A Better Way* (Rataxes, 118 BPM) | Dó maior (8B) | 66,98 s | 5,3% / 16,3% | 32,83 dB | −32,65 | 19,6% | 54,14 dB | 0,0527 |

- **O que as medidas indicam (sem afirmar que ouvimos):** diferentemente do áudio sintético, o `htdemucs.onnx` concentrou energia vocal forte no stem `vocals` (−25,25 a −32,65 dBFS), com contraste de **47,1 a 54,1 dB** entre trechos cantados e trechos sem voz, e correlação linear baixa na banda média entre voz e instrumental (**0,038 a 0,123**). A soma dos 4 stems reconstruiu a música original com **29,4 a 38,0 dB** de SNR. Se há vazamento audível ou artefatos de fase só pode ser julgado ouvindo os arquivos entregues fora do repositório.
- **Pacote de escuta gerado pelo script:**
  - **Música única (`Perspectives`):** original, voz, instrumental (`drums + bass + other`), os 4 stems separados e um trecho lado a lado (10 s original → 0,5 s silêncio → 10 s voz → 0,5 s silêncio → 10 s instrumental).
  - **Mashup real (22,61 s):** voz separada de *World Below the Brine* (120 BPM, Sol menor / 6A) ajustada em **+3,33%** (124 BPM) e **−1 semitom** (Fá# menor, relativa menor de Lá maior / 11B), alinhada no **primeiro tempo do compasso** (`96,640 s` na voz sobre `28,205 s` na base) sobre o instrumental separado de *Trancemutate* (124 BPM, Lá maior / 11B).

### 3. Mini-teste do SubRoformer (Perceptual FP16, 48 kHz) vs `htdemucs`

Executado no mesmo PC e limite de 4 threads usando o repositório oficial `ArchiMickey/SubRoformer` (commit fixado `adb2424e99b00393602f365a22a3ed831fc276fe`) e o checkpoint oficial `subroformer_base_4stem_1400000_ema_perceptual_finetuned_200000_fp16.safetensors` (**207.349.784 bytes / 207,3 MB**, SHA-256 `c0ac06e4a16ce7e765ea6622b7d58bfa58957a03cab0fc42b15387a399c6c177`). O núcleo neural `predict_mask(features)` exportou para ONNX (opset 17, **391.672.638 bytes / 391,7 MB**, SHA-256 `9b76365d630618a85f999512c71240f0fec01cadd322147da9772afbe6984384`).

| Medição (4 threads; tempos provisórios) | `htdemucs` (44,1 kHz) | `SubRoformer` Perceptual (48 kHz, bloco 2 s, `overlap=4`) |
| --- | --- | --- |
| PyTorch CPU | **0,52×** tempo real (124,7 s em 4 min; carga 44%) | **43,5×** tempo real (21,73 s/bloco = 4,23 s DSP + 15,75 s rede + 1,75 s DSP; carga 60–85%; **parado pelo limite de 6×**) |
| ONNX Runtime CPU (sem arena) | **0,60×** tempo real (72,5 s em 120 s de *Perspectives*, carga 12%, logo após o teste) | **16,7×** tempo real **só na rede neural** (8,37 s/bloco; **estourou o limite de 6×** antes do DSP) |
| Pico RSS (CPU) | 1.718 MB (PyTorch) / 3.520 MB (ONNX no script) | **1.589 MB** (PyTorch CPU) |
| Equivalência ONNX CPU vs PyTorch | SNR 49,7–53,1 dB (stems) | **SNR 114,03 dB** (`max_abs_diff = 2,1e-5`, `RMSE = 6e-7`) |
| ONNX DirectML GPU (RTX 3070) | **Reprovado** (explosão numérica, SNR −75 a −160 dB) | **Aprovado: SNR 110,63 dB** (`max_abs_diff = 5,6e-5`) · só a rede: **0,402 s/bloco** (**0,80×** tempo real); com DSP em Python `dsp`: 4,02 s/bloco (8,05×) |

Os mesmos dois arquivos de escuta (lado a lado de *Perspectives* e mashup de 22,61 s de *World Below the Brine* sobre *Trancemutate*, com os mesmos trechos e volume RMS igualado) foram gerados via ONNX DirectML (equivalência 110,63 dB) para comparação auditiva direta pelo dono do projeto. Como o `SubRoformer` excedeu o teto de 6× em CPU (mesmo só na rede ONNX), a execução das 4 faixas completas de 120 s em CPU foi interrompida conforme o critério de parada do teste.

### 4. Uso de disco medido

| Item | Tamanho medido |
| --- | --- |
| Pesos PyTorch `955717e8-8726e21a.th` (FP16) | 84,1 MB |
| Pesos ONNX `htdemucs.onnx` (FP32) | 174,3 MB |
| Runtime ONNX (já presente no app em `media/`) | **0 MB extras** (no ambiente de teste: 22,8 MB wheel / 66,6 MB instalado) |
| Ambiente Python + PyTorch CPU (ambiente de teste) | **1.657,8 MB** (só `torch`: 1.183,2 MB instalado; wheel 205,4 MB) |
| 4 stems de 4 min em WAV float32 (44,1 kHz) | 338,7 MB (estimativa a 48 kHz: ~368,6 MB) |
| 4 stems de 4 min em WAV int16 (44,1 kHz) | 169,3 MB |
| 4 stems de 4 min em FLAC 24 bits (44,1 kHz) | 126,2 MB |
| **4 stems de 4 min em FLAC 16 bits (44,1 kHz)** | **45,2 MB** (recomendado para `stems/`) |

## Como o cache, o cancelamento e o motor funcionam juntos

- **Onde ficam os pesos:** fora do repositório; em `<dados-do-app>/models/`, conferidos por SHA-256 antes de abrir a sessão ONNX (mesmo padrão de `media/BeatAnalysis.cpp`).
- **Onde ficam os stems:** em `stems/<sha256-do-wav>/` dentro da pasta do projeto (como prevê [engenharia.md](../engenharia.md)), com 4 arquivos FLAC 16 bits (~45 MB por música) e um manifesto pequeno com versão do modelo e soma de verificação. Limite configurável com limpeza LRU, igual ao `StretchCache`.
- **Cancelamento:** o processo auxiliar reporta progresso por segmento via stdout; cancelar encerra a árvore do processo (Job Object no Windows / grupo no Linux) e apaga a pasta temporária do trabalho sem deixar restos.
- **Tempo de espera na Sala:** ~2 a 3 minutos em CPU é longo demais para a troca imediata de uma música recém-adicionada. Por isso, a separação roda sob demanda (ao pedir mashup ou escolher troca por stems) e em segundo plano; se os stems não ficarem prontos a tempo de uma troca na Sala, o app cai para troca de graves sem silêncio (RNF-13).

## O que derrubaria esta recomendação

1. **Bloqueio jurídico na Opção 4 e falha no `SubRoformer`:** se o dono do projeto rejeitar a dúvida jurídica da Opção 4 e o `SubRoformer` não rodar em tempo/memória aceitáveis em CPU via ONNX, será preciso reavaliar outro modelo aberto ou rodar via GGUF.
2. **Memória em C++ acima do aceitável:** se o processo auxiliar C++ com `DisableCpuMemArena()` ainda passar de ~2,5 GB de pico em PC de 16 GB, será preciso reduzir o segmento ou avaliar FP16/quantização.
3. **Qualidade em voz real:** se a escuta dos áudios reais ou das músicas próprias na F3B-06 mostrar vazamento inaceitável com `htdemucs`, será preciso avaliar `SubRoformer` ou `htdemucs_ft` (~4× mais lento).
4. **Incompatibilidade de operadores no ONNX Runtime 1.32.0:** o teste usou ONNX Runtime 1.20.1; a F3B-04 deve validar o grafo diretamente na versão 1.32.0 já ligada em `media/`.

## Consequências

- O instalador do app não cresce com Python nem PyTorch (economia de ~1,66 GB em disco) e reaproveita ONNX Runtime e FFTW já mantidos no repositório.
- O processo auxiliar em C++ precisa implementar STFT/iSTFT + `complex-as-channels` (~200–300 linhas com FFTW) e, se a Opção 4 for escolhida, o leitor restrito de `.th` (~400–600 linhas) mais o grafo ONNX sem pesos.
- GPU fica desligada por padrão até que um provedor passe na equivalência numérica.
- As tarefas F3B-01, F3B-02, F3B-03 e F3B-10 do [plano da fase 3B](../plano-fase-3b.md) já podem andar em paralelo enquanto o dono do projeto ouve os exemplos e decide o caminho dos pesos.
