# F1-15: teste de risco da análise musical (Essentia, Beat This! e libkeyfinder)

- **Data:** 2026-12-20
- **Tarefa / Issue:** F1-15 (#67) — Requisitos **RF-16**, **RF-18**, **RNF-08** e **RNF-12**
- **Estado:** concluído. O dono do projeto escolheu o **Beat This!** para batida e tempo 1 e a **`libkeyfinder`** para o tom ([ADR 0008](../adr/0008-analise-beat-this-e-libkeyfinder.md)).
- **Base de código usada para decodificação:** commit `2219463` da `main` (`media/decodeToWav`, F1-4 parte 1).
- **Privacidade:** nenhuma música comercial, nome de faixa, artista, nome de arquivo, áudio ou imagem de onda entra neste relatório ou no repositório. As 18 faixas são identificadas apenas pelos códigos `M01` a `M18`. A tabela de correspondência, os WAVs, os AACs e as páginas de audição ficam exclusivamente fora do repositório, em `D:\deejAi-analise\`.

---

## Resposta curta

### Decisões do dono do projeto (2026-12-20)

- **Batida e tempo 1 (downbeat): Beat This!**
  - Na audição cega das 18 músicas no celular (`D:\deejAi-analise\results\listening.json`), o **Beat This!** recebeu **18/18 "sim"** em batida e **18/18 "sim"** no tempo 1 (com as ressalvas honestas registradas abaixo em `M07`, `M13`, `M17` e `M18`).
  - A **Essentia** recebeu **15 "sim"**, **1 "quase"** (`M02`, levemente fora do tempo no meio), **1 "não"** (`M06`, no contratempo) e **1 "não sei"** (`M05`, um trecho não tocou no celular), e **não** fornece downbeats nativamente.

- **Tom (RF-16 / RF-18): `libkeyfinder` 2.2.8.**
  - As duas bibliotecas deram o mesmo tom em **15 de 18** músicas. Nas 3 em que discordam, o dono do projeto ouviu os dois tons tocados por um piano, sem saber qual era qual: preferiu a `libkeyfinder` em **2** (`M06`, `M15`) e **nenhuma** em 1 (`M14`).
  - É uma indicação, não uma prova: são só 3 músicas, e o dono do projeto respondeu "quase" para o tom errado de controle em 4 das 6 músicas respondidas, embora nunca o tenha preferido.
  - Pesou também a integração: ela compila em C++ no Windows sem ajustes e analisa 4 minutos em `1,16 s`. A Essentia não tem pacote pronto para o nosso compilador.
- **Beat This! em C++:** com o mesmo conversor de áudio do Python (soxr), o ONNX Runtime deu **as mesmas 8.367 batidas e os mesmos 2.154 tempos 1** nas 18 músicas. Detalhes em [Beat This! em C++](#beat-this-em-c-com-onnx-runtime).

**O que o app precisa compensar:** metade ou dobro do andamento (`M09`, `M13`, `M18`), trechos sem batida marcada no fim da música (`M07`, `M13`) e tom incerto, que deve aparecer como sugestão.

### Síntese das medições técnicas (RNF-08 e licenças)

| Biblioteca | O que cobre (RF-16) | Tempo p/ 4 min (CPU) | Pico de RAM | Licença (código / modelos) | Compatível AGPLv3? |
| --- | --- | --- | --- | --- | --- |
| **Beat This!** (`1.1.0`, `final0`) | Batidas, downbeats, BPM (derivado) | **`6,24 s`** med. (`5,39–5,44 s` CPU limpa; 8 threads) | `1.201 MB` (PyTorch) | **MIT / MIT** *(ressalva de datasets de treino)* | **Sim** |
| **Essentia** (`essentia.js` `0.1.3` WASM) | BPM, batidas, **tom**, energia | **`9,53 s`** med. (`8,72–9,04 s` CPU limpa; `KeyExtractor` só: `0,47 s`) | `200–566 MB` | **AGPL-3.0** / sem modelo *(modelos ML do MTG são CC BY-NC-SA 4.0 — proibidos)* | **Sim** (só DSP) |
| **`libkeyfinder`** (`2.2.8` C++ + FFTW `3.3.10`) | **Tom** apenas | **`1,16 s`** med. (`1,14–1,19 s`; 1 thread C++ nativo) | `58,5–207,4 MB` | **GPL-3.0-or-later** + **GPL-2.0-or-later** (FFTW) / sem modelo | **Sim** |
| **madmom** *(descartado)* | Batidas, downbeats | Não executado | — | BSD-2-Clause / **CC BY-NC-SA 4.0** (proíbe uso comercial) | **Não** |

---

## Versões fixas, ambiente e licenças oficiais

### Ambiente de medição

| Item | Valor |
| --- | --- |
| Máquina | Windows 11, AMD Ryzen 7 3800X (8 núcleos / 16 threads), 32 GB RAM |
| Isolamento | Todo o experimento em `D:\deejAi-analise\` (nada global, nada no `PATH`, nada no repositório, nada no `vcpkg` do projeto) |
| Node.js | `v26.15.1` (para `essentia.js`) |
| Python | `3.12.10` em `.venv` isolado (para `beat-this` e scripts de medição) |
| Compilador C++ | MSVC `19.44.35207` (VS 2022 Build Tools), CMake + Ninja (compilação da `libkeyfinder`/FFTW limitada a 6 processos) |
| WSL | Não instalado neste PC |
| Amostra | 18 arquivos MP3 comerciais do dono do projeto (`M01`–`M18`), somando `75,04 min` (`2m10s` a `8m56s`, mediana `3m42s`) |

> **Nota sobre gêneros musicais:** os cabeçalhos ID3 dos 18 MP3 não traziam gêneros musicais úteis (16 vazios, 1 `"Music"`, 1 `"Entertainment"`). Seguindo a regra de privacidade, nenhuma faixa foi pesquisada na internet nem rotulada por suposição.

### Licenças verificadas nas fontes oficiais

| Biblioteca | Versão / commit / hash | Licença do código | Licença dos modelos / dados | Compatível com AGPLv3? | Fontes oficiais |
| --- | --- | --- | --- | --- | --- |
| **Essentia** (C++ / DSP) | Núcleo `2.1-beta6-dev` (via `essentia.js@0.1.3`) | **AGPL-3.0** | `RhythmExtractor2013` e `KeyExtractor` são DSP sem modelo treinado. **Modelos ML opcionais do MTG são CC BY-NC-SA 4.0** (incompatíveis) | **Sim** (somente DSP; **não** os modelos ML do MTG) | [COPYING.txt (MTG/essentia)](https://github.com/MTG/essentia/blob/master/COPYING.txt), [Modelos Essentia](https://essentia.upf.edu/models.html) |
| **Essentia.js** (WASM) | `0.1.3` (npm) | **AGPL-3.0** | Igual acima (apenas DSP usado) | **Sim** | [LICENSE (MTG/essentia.js)](https://github.com/MTG/essentia.js/blob/master/LICENSE) |
| **Beat This!** | `beat-this==1.1.0` (`torch==2.6.0+cpu`, `final0.ckpt` de `77,30 MB`) | **MIT** | **MIT** (pesos publicados `final0..2`, `small0..2`, etc.). Os autores registram ressalva de que parte dos datasets de treino contém áudio com copyright/CC restrito, cabendo avaliação de uso | **Sim** (código e pesos MIT; requer ciência da ressalva de dados de treino) | [LICENSE (CPJKU/beat_this)](https://github.com/CPJKU/beat_this/blob/main/LICENSE), [README — License](https://github.com/CPJKU/beat_this/blob/main/README.md#license) |
| **`libkeyfinder`** | `2.2.8`, commit `b33b5a88e04a5182dd19c38c57762925631118fd` (SHA-256 zip `8151739d…c3b40`) | **GPL-3.0-or-later** (conferido em `LICENSE` e cabeçalho de `src/keyfinder.h`) | Sem modelos treinados (perfis tonais em código) | **Sim** | [LICENSE (mixxxdj/libkeyfinder 2.2.8)](https://github.com/mixxxdj/libkeyfinder/blob/2.2.8/LICENSE) |
| **FFTW** *(dep. da `libkeyfinder`)* | `3.3.10` (SHA-256 tar.gz `56c93254…e026467`) | **GPL-2.0-or-later** (`COPYRIGHT` no tarball oficial; header `fftw3.h` permissivo) | Não se aplica | **Sim** (GPLv2 ou posterior é compatível com AGPLv3) | [fftw.org (3.3.10)](https://www.fftw.org/fftw-3.3.10.tar.gz) |
| **madmom** *(não usado)* | Não instalado (descartado por licença) | BSD 2-Clause | **CC BY-NC-SA 4.0** para todos os arquivos de dados/modelos (`.npy`, `.npz`, `.h5`, `.hdf5`, `.pkl`, `.mat`, incluindo Processors serializados) — **proíbe uso comercial** | **Não** (cláusula NonCommercial conflita com a AGPLv3) | [LICENSE (CPJKU/madmom)](https://github.com/CPJKU/madmom/blob/main/LICENSE) |

### Por que a Essentia rodou via `essentia.js` (WebAssembly)

- O pacote oficial `essentia` no PyPI (`2.1b6.dev1438`) **não publica wheels para Windows** (apenas `manylinux` Linux e `macosx`), e o WSL não está instalado neste PC.
- Usamos portanto **`essentia.js@0.1.3`** no Node.js local. O algoritmo `Resample` do WASM lança exceção C++ (`6093776`) e `RhythmExtractor2013` assume estritamente `44.100 Hz` mono; por isso reamostramos o WAV de 48 kHz para mono 44,1 kHz com `soxr==0.5.0.post1` (qualidade `HQ`, fase linear — mesma biblioteca usada pelo Beat This!), somando essa etapa ao tempo total.
- Em C++ nativo, os mesmos algoritmos DSP tendem a rodar mais rápido e com menos RAM do que no WASM, mas **a Essentia C++ nativa no Windows não foi compilada nem medida aqui**.

---

## Passo 1: decodificação com `media/decodeToWav` (F1-4 parte 1)

Compilamos um executável local fora do repositório (`D:\deejAi-analise\decoder\decode_cli.exe`) ligando `media/PlatformFile.cpp`, `media/WavWriter.cpp` e `media/MediaImporter.cpp` (`2219463`) com o FFmpeg `9.1` do `vcpkg`.

| Métrica (`decodeToWav` → WAV 48 kHz, float 32 bits) | Resultado nas 18 faixas |
| --- | --- |
| Sucesso / Avisos / Truncamentos / RF64 | **18 / 18** OK · **0** avisos · **0** truncadas · **0** RF64 |
| Formato de origem | 18 MP3 estéreo: 16 em `44.100 Hz` e 2 em `48.000 Hz` (`M11`, `M18`) |
| Diferença de duração (`WAV − MP3 container`) | **`−0,06 ms` a `+0,29 ms`** (`0,00 ms` exatos nas duas faixas em 48 kHz) |
| Tempo de decodificação por faixa | Mín. `0,68 s` · Mediana `1,15 s` · Máx. `3,44 s` (`M13`, 8m56s) |

Todas as bibliotecas de análise (`essentia.js`, `Beat This!` e `libkeyfinder`) receberam exatamente esses mesmos 18 WAVs de 48 kHz.

---

## Passo 2: desempenho e uso de memória (RNF-08)

A **RNF-08** exige que uma faixa de **4 minutos** seja analisada em **menos de 30 s**, sem separar stems. Aqui tudo rodou só na CPU.

| Métrica | Essentia (`essentia.js` 0.1.3 WASM, 1 thread) | Beat This! (`final0`, PyTorch CPU, 8 threads) | `libkeyfinder` (`2.2.8` C++ nativo, 1 thread, só tom) | Meta (RNF-08) |
| --- | --- | --- | --- | --- |
| Carga inicial | `65,8 ms` (boot WASM; `58,6 MB`) | `244,6 ms` (checkpoint local `77,3 MB`) | ~instantânea (processo nativo `1,79 MB`) | — |
| Tempo bruto por faixa (mín / med / máx) | `4,99 s` / `9,03 s` / `22,21 s` | `3,73 s` / `5,87 s` / `14,94 s` | `0,63 s` / `1,07 s` / `2,59 s` | — |
| **Tempo normalizado p/ 4 min** (bateria completa) | **`8,73 s` / `9,53 s` / `11,26 s`** | **`5,33 s` / `6,24 s` / `8,50 s`** | **`1,14 s` / `1,16 s` / `1,19 s`** | **< 30,0 s** |
| **Tempo normalizado p/ 4 min** (CPU limpa) | **`8,72–9,04 s`** (`M07`, `M08`, `M09`, `M16`) | **`5,39–5,44 s`** (`M09`, `M12`) | **`1,14–1,19 s`** (CPU prévia `0%–12%`) | **< 30,0 s** |
| Quebra interna (mediana) | `RhythmExtractor2013`: `8,18 s` · `KeyExtractor`: **`0,48 s`** | Inferência neural: `5,61 s` · restante: `~0,26 s` | Leitura WAV + `progressiveChromagram`: `1,07 s` | — |
| Pico de memória (`Working Set`) | `200–566 MB` (med. `316,5 MB`) | `513–1.057 MB` RSS; pico processo **`1.201 MB`** | `58,5–207,4 MB` (med. `92,5 MB`, com WAV em RAM) | — |

**Repetições em CPU calma (quando outro agente concorreu na 1ª bateria):**
- Essentia: `M07` `10,96 → 9,04 s`, `M08` `11,26 → 8,79 s`, `M09` `10,64 → 8,73 s`, `M16` `10,13 → 8,72 s`. O BPM se repetiu; as posições das batidas não foram comparadas.
- Beat This!: `M09` `7,16 → 5,39 s`, `M12` `8,50 → 5,44 s`. A quantidade de batidas e de tempos 1 se repetiu; as posições não foram comparadas.
- Combinação **Beat This! + `libkeyfinder`** soma **`~6,6–7,4 s`** por 4 minutos em CPU — cerca de **4× abaixo do teto de 30 s da RNF-08**.

---

## Passo 3: batida e tempo 1 — medições e resultado da audição do dono do projeto

### Achado técnico sobre quantização de 20 ms no Beat This!

O `Postprocessor(type="minimal", fps=50)` do Beat This! devolve tempos de batida quantizados em múltiplos de **`20,0 ms`** (`1 / 50 s`). Derivar o BPM por `60 / mediana(diff(beats))` cria degraus artificiais de 1 a 3 BPM (ex.: `128,0 → 130,43 BPM` em `M04`, `139,0 → 136,36 BPM` em `M10`, `145,9 → 142,86 BPM` em `M16`). Usando a **média dos intervalos regulares** (dentro de ±12% da mediana), esses degraus diminuem. A exatidão do BPM não foi medida, porque falta uma referência independente. Na Essentia (`RhythmExtractor2013` a 44,1 kHz, hop 512), a grade interna é de `11,61 ms`.

### Resultado da 1ª audição cega (`D:\deejAi-analise\results\listening.json`)

O dono do projeto ouviu as 18 músicas no celular (`celular/1_de_3.html` a `3_de_3.html`, AAC 96 kbps embutido, ordem A/B cega):

| Métrica auditiva (18 faixas) | Beat This! (`final0`) | Essentia (`essentia.js` `0.1.3`) |
| --- | --- | --- |
| **Batida ("O clique cai na batida?")** | **18 Sim**, 0 Quase, 0 Não, 0 Não sei | **15 Sim**, 1 Quase (`M02`), 1 Não (`M06`), 1 Não sei (`M05`) |
| **Tempo 1 ("O clique agudo cai no 1?")** | **18 Sim**, 0 Quase, 0 Não, 0 Não sei | *Não suportado nativamente* |
| **Tom ("O acorde combina com a música?")** | *Não suportado* | **11 Sim**, 5 Quase (`M04`, `M05`, `M10`, `M15`, `M17`), 2 Não (`M06`, `M14`) — *inconclusivo* |

**Decisão do dono do projeto:** **Beat This! escolhido para batida e tempo 1.**

### Tabela consolidada de batidas e audição por código (`M01`–`M18`)

Legenda das respostas: `S` = Sim, `Q` = Quase, `N` = Não, `?` = Não sei.

| Código | Dur. | Essentia BPM | Beat This! BPM¹ | Relação | F1 @70ms / @20ms | Offbeat @70ms | Δt med. @70ms² | Audição BT (b / 1) | Audição Ess (b / t) | Resumo das observações do dono do projeto (sem nomes) |
| --- | ---: | ---: | ---: | --- | --- | ---: | ---: | --- | --- | --- |
| `M01` | 2m10s | 119,98 | 120,00 | 1× | 0,934 / **0,444** | 0,055 | −20,6 ms | `S / S` | `S / S` | Tempo ficou certinho |
| `M02` | 2m57s | 144,76 | 144,98 | 1× | **0,836** / **0,366** | 0,136 | −21,3 ms | `S / S` | **`Q`** `/ S` | Essentia pareceu levemente fora do tempo no meio |
| `M03` | 3m55s | 155,63 | 156,80 | 1× | 0,976 / 0,946 | 0,000 | −1,9 ms | `S / S` | `S / S` | — |
| `M04` | 2m27s | 128,06 | 128,01 | 1× | 0,908 / 0,769 | 0,061 | +8,8 ms | `S / S` | `S /` **`Q`** | — |
| `M05` | 3m18s | 129,94 | 130,05 | 1× | 0,939 / 0,894 | 0,017 | −3,5 ms | `S / S` | **`?`** `/` **`Q`** | Trecho do meio da Essentia não tocou no celular; pediu acorde um pouco mais agudo |
| `M06` | 3m56s | 129,99 | 130,00 | 1× | **0,000 / 0,000** | **0,998** | — | `S / S` | **`N / N`** | Essentia pareceu no contratempo ("off tempo") |
| `M07` | 2m14s | 150,18 | 149,97 | 1× | 0,921 / 0,834 | 0,025 | −7,8 ms | `S / S` | `S / S` | Fim do Beat This! soou estranho no outro/encerramento; restante bom |
| `M08` | 7m53s | 123,97 | 124,00 | 1× | 0,995 / 0,963 | 0,000 | +0,7 ms | `S / S` | `S / S` | Bom |
| `M09` | 4m01s | 137,39 | 68,99 | **0,5×** | **0,670** / **0,290** | 0,632 | +21,8 ms | `S / S` | `S / S` | — |
| `M10` | 4m02s | 139,04 | 139,04 | 1× | 0,964 / 0,675 | 0,015 | −15,3 ms | `S / S` | `S /` **`Q`** | — |
| `M11` | 5m00s | 102,92 | 102,99 | 1× | 0,943 / 0,753 | 0,024 | −12,4 ms | `S / S` | `S / S` | — |
| `M12` | 3m30s | 139,81 | 139,87 | 1× | 0,983 / 0,691 | 0,006 | +14,5 ms | `S / S` | `S / S` | — |
| `M13` | 8m56s | 155,11 | 78,87 | **0,5×** | **0,636** / 0,577 | 0,636 | +0,3 ms | `S / S` | `S / S` | Fim da Essentia não seguiu bem o ritmo; Beat This! não marcou batidas no trecho final (`0` cliques) |
| `M14` | 6m33s | 94,62 | 94,92 | 1× | 0,983 / 0,910 | 0,002 | −6,5 ms | `S / S` | `S /` **`N`** | Acorde de fundo (já 1 oitava acima) pareceu uma buzina |
| `M15` | 4m44s | 104,04 | 103,95 | 1× | 0,992 / 0,818 | 0,000 | −11,5 ms | `S / S` | `S /` **`Q`** | Achou que o tom do acorde poderia ser um pouco mais baixo, sem certeza |
| `M16` | 3m28s | 145,28 | 145,91 | 1× | 0,994 / 0,531 | 0,000 | +18,8 ms | `S / S` | `S / S` | — |
| `M17` | 3m02s | 101,04 | 101,00 | 1× | **0,000 / 0,000** | **0,993** | — | `S / S` | `S /` **`Q`** | **Ressalva:** respondeu `S` às duas, mas as grades estão meia batida trocadas (uma está errada) |
| `M18` | 2m56s | 132,11 | 66,01 | **0,5×** | **0,654** / **0,190** | 0,645 | +26,2 ms | `S / S` | `S / S` | Cliques do Beat This! pareceram meio lentos (metade do andamento) |

¹ BPM do Beat This! derivado da média dos intervalos regulares (dentro de ±12% da mediana).  
² `Δt = tempo_BeatThis − tempo_Essentia` nos pares casados dentro de 70 ms.

### Ressalvas honestas sobre a 1ª audição e os cliques

1. **Contradição na `M17`:** o dono do projeto marcou "sim" para a batida nas duas opções, mas Essentia e Beat This! estão exatamente meia batida trocadas (`F1@70ms = 0,000` e `offbeat F1@70ms = 0,993`). Portanto **uma das duas respostas está errada** — a 1ª audição não comprova qual das duas acertou a cabeça da batida em `M17`.
2. **Limites observados no Beat This! (que valem atenção na F1-16/F1-18):**
   - Na **`M13`**, o trecho final de 12 s não teve nenhuma batida marcada pelo Beat This! (`15 / 16 / 0` cliques nos 3 trechos, contra `30 / 31 / 27` na Essentia). A página móvel avisou quando o trecho não tinha cliques; a causa não foi investigada; uma hipótese é a falta do pós-processamento DBN em trechos sem percussão clara.
   - Na **`M07`**, o trecho final (encerramento/outro) soou estranho nos cliques do Beat This! (`25` cliques contra `30` na Essentia; `IBI CV = 16,5%`).
   - Na **`M18`**, o Beat This! marcou metade do andamento (`66,01` vs `132,11` BPM), o que o dono do projeto percebeu como cliques "meio lentos" (embora ainda no tempo; metade e dobro combinam nas regras de emenda do `engenharia.md`).
3. **Falha pontual no celular em `M05`:** o trecho do meio da Essentia não reproduziu no celular durante a audição, gerando a resposta `?` (não sei) em batida.
4. **Mudança de altura do acorde no meio do teste de tom:** nas faixas `M01`–`M12` o acorde contínuo de órgão estava grave (em `M05` o dono do projeto pediu um pouco mais agudo); nas faixas `M13`–`M18`, o acorde foi subido uma oitava (`step7_key_octave_up.py`), mas em `M14` o som contínuo "pareceu uma buzina". Isso tornou inconclusiva a avaliação de tom da 1ª rodada.
5. **5 batidas sem clique nos últimos 30 ms dos trechos:** nos 108 trechos de 12 s havia **`2.649`** batidas na janela total e **`2.644`** cliques renderizados (`5` batidas caíram nos últimos 30 ms e foram omitidas para não cortar o clique no fim do arquivo). Nos `2.644` cliques renderizados, a medição nos arquivos em disco (repetida também independentemente por outro agente) confirmou erro máximo absoluto de **`0,0103 ms`** (`< 1,0 ms`).
6. **Formato usado na audição:** a audição final foi feita no celular com áudio em **AAC de 96 kbps** (`MediaEncodingProfile.CreateM4a(Low)`), verificado sem deslocamento temporal em relação ao WAV de 48 kHz.

---

## Passo 4: avaliação do tom — `libkeyfinder` 2.2.8 vs Essentia

### Compilação e validação sintética da `libkeyfinder`

Compilamos **FFTW `3.3.10`** (estático, `4,97 MB`) e **`libkeyfinder` `2.2.8`** (commit `b33b5a88e04a5182dd19c38c57762925631118fd`, estático, `1,55 MB`) em `D:\deejAi-analise\env-keyfinder\` usando MSVC 2022 + CMake + Ninja (`--parallel 6`), sem nenhum patch, em **54 s** no total. O binário de teste (`keyfinder_cli.exe`) ficou com **`1,79 MB`**.

Antes de rodar nas músicas reais, validamos a biblioteca em **6 sinais sintéticos** de 8 s a 48 kHz (progressão diatônica I–IV–V–I / i–iv–v–i), comparando o modo streaming (`progressiveChromagram`) com o modo de arquivo inteiro (`keyOfAudio`):

- **6/6 aprovados** (`C major / 8B`, `A minor / 8A`, `F# major / 2B`, `D minor / 7A`, `Eb major / 5B`, `G minor / 6A`), com resultados idênticos entre streaming e arquivo inteiro.

### Comparação `libkeyfinder` vs Essentia nas 18 músicas

Resumo das relações entre `libkeyfinder` `2.2.8` e Essentia (`KeyExtractor`, perfil padrão `bgate`):
- **Igual:** **15 / 18** (`M01`–`M05`, `M07`–`M13`, `M16`–`M18`) — incluindo **11 de 11** músicas em que o dono do projeto respondeu "sim" na 1ª audição!
- **Relativa** (mesmo número Camelot, A↔B): **1 / 18** (`M15`: `11A` vs `11B` — curiosamente igual ao perfil diagnóstico `edma` da Essentia!).
- **Quinta** (±1 na roda de Camelot, mesmo modo): **1 / 18** (`M14`: `3A` vs `4A`).
- **Paralela** (mesma tônica, modo oposto): **0 / 18**.
- **Outro:** **1 / 18** (`M06`: `F menor / 4A` vs `Eb maior / 5B`).

**Todas as 3 divergências entre as duas bibliotecas (`M06`, `M14` e `M15`) estão dentro das 7 faixas onde o dono do projeto não respondeu "sim" na 1ª audição** (incluindo os dois únicos "não": `M06` e `M14`).

| Código | Essentia `bgate` (força) | Essentia `edma` (diag.) | `libkeyfinder` 2.2.8 | Relação KF vs Ess | Tempo KF (4 min) | Memória KF | 1ª audição (Ess) | Entra no teste de piano? |
| --- | --- | --- | --- | --- | ---: | ---: | :---: | :---: |
| `M01` | C maior (`8B`, 0,89) | C maior (`8B`) | C maior (`8B`) | igual | 1,17 s | 58,5 MB | `S` | Não |
| `M02` | E maior (`12B`, 0,87) | E maior (`12B`) | E maior (`12B`) | igual | 1,15 s | 75,8 MB | `S` | Não |
| `M03` | G maior (`9B`, 0,93) | G maior (`9B`) | G maior (`9B`) | igual | 1,16 s | 97,0 MB | `S` | Não |
| `M04` | Bb menor (`3A`, 0,94) | Bb menor (`3A`) | Bb menor (`3A`) | igual | 1,16 s | 64,9 MB | **`Q`** | **Sim** (2 opções) |
| `M05` | F menor (`4A`, 0,90) | F menor (`4A`) | F menor (`4A`) | igual | 1,15 s | 83,6 MB | **`Q`** | **Sim** (2 opções) |
| `M06` | Eb maior (`5B`, 0,74) | Eb maior (`5B`) | **F menor (`4A`)** | **outro** | 1,14 s | 97,7 MB | **`N`** | **Sim** (3 opções) |
| `M07` | C maior (`8B`, 0,91) | C maior (`8B`) | C maior (`8B`) | igual | 1,16 s | 60,2 MB | `S` | Não |
| `M08` | A maior (`11B`, 0,89) | A maior (`11B`) | A maior (`11B`) | igual | 1,15 s | 184,6 MB | `S` | Não |
| `M09` | Eb menor (`2A`, 0,67) | Eb menor (`2A`) | Eb menor (`2A`) | igual | 1,16 s | 99,2 MB | `S` | Não |
| `M10` | G menor (`6A`, 0,74) | G menor (`6A`) | G menor (`6A`) | igual | 1,16 s | 99,7 MB | **`Q`** | **Sim** (2 opções) |
| `M11` | A maior (`11B`, 0,94) | A maior (`11B`) | A maior (`11B`) | igual | 1,19 s | 120,8 MB | `S` | Não |
| `M12` | A menor (`8A`, 0,92) | A menor (`8A`) | A menor (`8A`) | igual | 1,16 s | 88,0 MB | `S` | Não |
| `M13` | B maior (`1B`, 0,94) | B maior (`1B`) | B maior (`1B`) | igual | 1,16 s | 207,4 MB | `S` | Não |
| `M14` | F menor (`4A`, 0,66) | F menor (`4A`) | **Bb menor (`3A`)** | **quinta** | 1,16 s | 155,1 MB | **`N`** | **Sim** (3 opções) |
| `M15` | A maior (`11B`, 0,83) | **F# menor (`11A`)** | **F# menor (`11A`)** | **relativa** | 1,18 s | 115,0 MB | **`Q`** | **Sim** (3 opções) |
| `M16` | D maior (`10B`, 0,92) | D maior (`10B`) | D maior (`10B`) | igual | 1,14 s | 87,3 MB | `S` | Não |
| `M17` | F# menor (`11A`, 0,70) | F# menor (`11A`) | F# menor (`11A`) | igual | 1,16 s | 77,5 MB | **`Q`** | **Sim** (2 opções) |
| `M18` | Bb menor (`3A`, 0,85) | Bb menor (`3A`) | Bb menor (`3A`) | igual | 1,15 s | 75,6 MB | `S` | Não |

### Resultado do teste cego de tom com piano

Respostas do dono do projeto no celular (`S` sim, `Q` quase, `N` não):

| Código | Essentia | `libkeyfinder` | Tom errado (controle) | Preferida |
| --- | :---: | :---: | :---: | --- |
| `M04` | `Q` | igual à Essentia | `Q` | a das bibliotecas |
| `M05` | `S` | igual à Essentia | `Q` | a das bibliotecas |
| `M06` | `Q` | `Q` | `N` | **`libkeyfinder`** |
| `M10` | `Q` | igual à Essentia | `Q` | a das bibliotecas |
| `M14` | `N` | `N` | `N` | nenhuma |
| `M15` | `Q` | `S` | `Q` | **`libkeyfinder`** |
| `M17` | — | igual à Essentia | — | o áudio deu erro no celular nas duas opções |

- O controle nunca foi o preferido, mas recebeu "quase" em 4 de 6. O ouvido de uma pessoa, em trechos de 12 s, separa mal um tom errado de um "quase".
- A `M17` não foi repetida: as duas bibliotecas dão o mesmo tom, então ela não muda a escolha.
- Na `M14` as duas podem ter errado.
- A causa do erro de reprodução no celular (`M17` e um trecho da `M05`) não foi encontrada.

### Como foi o teste de tom com piano (`D:\deejAi-analise\celular\tom.html`)

Feito para tirar a dúvida sobre o tom sem o problema do acorde contínuo de órgão/buzina:
- **Escopo:** apenas as 7 faixas `M04`, `M05`, `M06`, `M10`, `M14`, `M15` e `M17`, no mesmo trecho de `12,0 s` (`mid`) em todas as opções da mesma música.
- **Opções por música (17 no total):** tom da Essentia, tom da `libkeyfinder` (quando diferente — `M06`, `M14`, `M15`), e **um controle errado de propósito** (+6 semitons / trítono da Essentia, no mesmo modo). Ordem sorteada com semente fixa (`202612202`); chave guardada apenas em `D:\deejAi-analise\blind_key_tom.json`. A página não mostra biblioteca, nome do tom nem que existe controle.
- **Som de piano:** timbre percussivo sintetizado por código (ataque de 3,5 ms + harmônicos 1–6 com decaimento rápido dos agudos, sem som contínuo), tríade com fundamental entre `C4` e `B4` + baixo discreto uma oitava abaixo (`C3`–`B3`), repetido a cada 2 batidas do Beat This! (`10–13` acordes por trecho de 12 s). Codificado em AAC 96 kbps via Windows `MediaTranscoder` (`MediaEncodingProfile.CreateM4a(Low)`) e embutido em `tom.html` (`3,28 MB`).
- **Verificação espectral objetiva nos áudios gravados (`results\tom_freq_verification.json`):**
  - Nos **17/17 WAVs gravados em disco**: **0 amostras clipadas** (pico `0,665–0,809`), erro máximo de frequência medida nas 4 notas de cada acorde de **`0,505 Hz`** (**`4,43 cents`**), razão de magnitude esperado/errado entre **`47,5×` e `111,0×`**.
  - Nos **17/17 AACs (`.m4a`) decodificados de volta** via `media/decodeToWav`: duração `12,005 s` e erro máximo medido nas 3 notas da tríade na mixagem final **`≤ 0,54 Hz`**.
- **Teste E2E em modo celular no Chrome (`390×844`, touch ativado, sem autoplay liberado):**
  - Confirmou ausência de nomes de bibliotecas, tons, menção a controle ou `confirm()` no HTML; zero overflow horizontal.
  - Percorreu as 7 músicas com toques reais: **17/17 áudios AAC tocaram de verdade** (`currentTime > 0,05 s`, duração `~12,0 s`).
  - Validou todas as opções (`Sim`/`Quase`/`Não`/`Não sei`, `Qual combinou mais?` incluindo `Nenhuma` e `Tanto faz`, botão de pular, observação, persistência em `localStorage` após reload e texto curto copiado com **0** nomes privados ou de bibliotecas).

---

## O que cada biblioteca exigiria para entrar no app em C++ (F1-16)

*Esta seção separa o que foi medido acima da análise de integração no app C++20 com JUCE 9 (Windows MSVC + Linux Clang).*

### 1. Beat This! (já escolhido para batida e tempo 1)

- **Via ONNX Runtime (MIT):** modelo `final0` exportado para ONNX e executado em C++, sem Python no app. Medido abaixo.
- **Pré e pós-processamento em C++:** downmix mono + resample para `22.050 Hz` (`libswresample`, já presente em `media/`), STFT (`n_fft=1024`, `hop=441`), Mel Slaney 128 bandas + `log1p(1000*x)`, e pós-processador `minimal` (~40 linhas, sem `madmom`). Opcionalmente, interpolação parabólica nos 3 logits vizinhos para reduzir a quantização de `20 ms`.

#### Beat This! em C++ com ONNX Runtime

Prova feita fora do repositório, em `D:\deejAi-analise\onnx\`: modelo exportado em opset 17, ONNX Runtime `1.32.0`, programa em C++20 (MSVC) com todas as etapas. A régua era: cada batida a no máximo 20 ms da referência em Python e até 1% de batidas sobrando ou faltando por música.

| Configuração | Batidas iguais à referência | Tempos 1 iguais | Pior música |
| --- | --- | --- | --- |
| `final0`, áudio reamostrado com soxr, como no Python | **8.367 de 8.367** | **2.154 de 2.154** | nenhuma diferença |
| `final0`, `libswresample` com filtro mais longo | 8.364 de 8.367, com 12 a mais | 2.137 de 2.154, com 6 a mais | `M09`: 1,1% (passa um pouco da régua) |
| `small0` (modelo de 8 MB), mesma `libswresample` | 8.132 de 8.367, com 373 a mais | 2.041 de 2.154, com 167 a mais | `M12`: 26,6%; `M09`: 19,6% |

- **O `small0` está descartado.**
- **A diferença nasce na reamostragem para 22.050 Hz.** A F1-16 precisa decidir entre usar soxr e aceitar a `libswresample`.
- **Tempo para 4 minutos (`M09`):** 17,1 s com 1 thread, 10,4 s com 2 e 8,9 s com 4. A RNF-08 pede menos de 30 s.
- **Memória:** pico de 1,6 GB, alto demais para rodar enquanto a música toca. Em um teste do modelo em Python, com 2 threads, desligar a reserva de memória do ONNX Runtime (`enable_cpu_mem_arena`) baixou o pico de 1.466 para 775 MB, com 23% mais tempo.
- **Tamanho:** `onnxruntime.dll` com 20,6 MB e modelo com 83,2 MB; comprimidos, cerca de 83 MB no total.
- **Entradas difíceis:** silêncio, arquivo vazio, 100 amostras, 1 s, mono e valores inválidos (NaN) não derrubaram o programa.

### 2. Tom: `libkeyfinder` vs Essentia

| Critério de integração C++ | `libkeyfinder` 2.2.8 + FFTW 3.3.10 | Essentia (`KeyExtractor`) |
| --- | --- | --- |
| Build no Windows (MSVC 2022) | **Medido:** compilou estaticamente do zero em **54 s** (CMake + Ninja), **sem nenhum patch** | Sem port mantido no `vcpkg` para MSVC moderno; exige Eigen, FFTW3/KissFFT, YAML-Cpp e ajustes POSIX→MSVC (ou usar `essentia.js` WASM de `~2,5 MB` via WebView/Node) |
| Tamanho no binário | **Medido:** `keyfinder.lib` (`1,55 MB`) + `fftw3.lib` (`4,97 MB`); executável final **`1,79 MB`** | C++ nativo bem maior; `essentia.js` WASM pesa `~2,5 MB` |
| Custo de execução (4 min) | **Medido:** **`1,16 s`** (C++ nativo, 1 thread) | **Medido:** **`0,47 s`** só `KeyExtractor` (WASM; exige áudio mono 44,1 kHz) |
| Licença | **GPL-3.0-or-later** + **GPL-2.0-or-later** (FFTW) — compatíveis com AGPLv3 | **AGPL-3.0** (só DSP) — compatível com AGPLv3 |
| Energia (RF-16) | Não cobre (calculável em C++ puro por RMS/LUFS sem dependência extra) | Cobre, mas também é trivial em C++ puro |

**Combinação escolhida:** Beat This! (ONNX Runtime, MIT) + `libkeyfinder` (GPL-3.0-or-later, com FFTW) + energia calculada por nós em C++.

---

## O que **não** foi verificado

1. **Essentia C++ nativa no Windows (MSVC) e no Linux (Clang):** medida apenas via `essentia.js` WASM.
2. **`libkeyfinder` e o Beat This! em C++ no Linux (Clang):** testados apenas no Windows.
3. **Tom conferido por músico ou por partitura:** só houve a audição de uma pessoa.
4. **Qual biblioteca acertou a batida na `M17`.**
5. **Variedade de estilos:** os arquivos não trazem o gênero, e ninguém classificou a amostra.
6. **Cálculo de energia e blocos de 8, 16 e 32 batidas:** fora do escopo da F1-15.
7. **Faixas fora de compasso 4/4 (3/4, 6/8):** todas as 18 faixas da amostra foram estimadas em 4/4 pelo Beat This!.

---

## Próximo passo

F1-16 (#68): levar o Beat This! e a `libkeyfinder` para o app, com cache, trabalho em segundo plano, memória menor e a escolha do conversor de áudio.
