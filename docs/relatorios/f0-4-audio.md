# Relatório F0-4: teste de risco do áudio e avaliação do Tracktion Engine

- **Data:** 2026-12-19
- **Tarefa / Issue:** F0-4 (#7) — Requisitos RNF-01, RNF-02 e RNF-12
- **Estado:** **medições offline concluídas; medições com placa de som (WASAPI) pendentes**
- **Dados brutos:** [f0-4-offline-minimal.json](dados/f0-4-offline-minimal.json), [f0-4-offline-minimal-debug.json](dados/f0-4-offline-minimal-debug.json) e [f0-4-offline-tracktion.json](dados/f0-4-offline-tracktion.json)
- **Dados pendentes (após execução com Ricardo):** `docs/relatorios/dados/f0-4-wasapi.json`

## Resumo executivo

A prova offline do tocador mínimo passou em **Debug e Release** (`4/4` testes no `ctest`) com **erro `0`**, **zero alocações**, **zero travas** e **zero esperas** naquilo que o medidor cobre. O Tracktion Engine (commit `7fc40718905c2e98804584831725cb39810681e5`, compatível com o JUCE 9.0.7 fixado do projeto) também passou na renderização offline (erro `0`), no comando mínimo `move_clip` (aplicar, desfazer e refazer com diferença `0`) e no playback estéreo em tempo real (`-3 dB` pela lei de pan padrão de potência igual).

Por outro lado, a medição ampliada da thread de áudio **encontrou travas reais e recorrentes dentro do Tracktion Engine** durante o estado estável (188 callbacks, 1 clipe, sem plugins): **738 chamadas a `CriticalSection` (~3,93/callback)**, **737 a `SRWLock` (~3,92/callback)** e **346 a `std::mutex` (~1,84/callback)**, além de **2 `operator new` e 1 `malloc` no aquecimento (4 primeiros callbacks)**. Com o medidor antigo (só `EnterCriticalSection`), `SRWLock`, `std::mutex` e `malloc` teriam passado despercebidos.

**Importante:** o nosso lado medido aqui é **apenas um tocador mínimo de um WAV em memória** (~75 linhas em [AudioProbe.cpp](../../probes/AudioProbe.cpp)). Ele **não é** um motor equivalente ao Tracktion Engine (não tem mixer, efeitos, automação, time-stretch, MIDI nem plugins VST3). As medições com placa de som real (WASAPI compartilhado e exclusivo) **ainda não foram executadas** e estão prontas em um único comando para Claude rodar combinando com Ricardo.

## Comparativo lado a lado

| Métrica | Tocador mínimo (próprio) | Tracktion Engine (`7fc40718`) |
| --- | --- | --- |
| Escopo medido | Toca 1 WAV em loop da RAM (sem mixer, efeitos, automação, VST3, MIDI ou time-stretch) | Motor completo (`Engine`, `Edit`, `WaveAudioClip`, `HostedAudioDeviceInterface`, `Renderer`, `UndoManager`) |
| Versão testada | Código em `probes/` + JUCE 9.0.7 (`ae9ad0d7`) | Commit `7fc40718905c2e98804584831725cb39810681e5` (`VERSION.md`: `3.5.0`; `Engine::getVersion()`: `Tracktion Engine v3.1.0`) |
| Licença | AGPLv3 (própria) | GPL-3.0-or-later (opção livre; compatível com AGPLv3) |
| Tamanho do código (módulos) | ~75 linhas (`AudioProbe.cpp`) | `72,51 MB` (`76.030.166` bytes em `modules/`) |
| Executável Release | `1,22 MB` (`1.280.512` bytes) | `12,65 MB` (`13.263.360` bytes — ~10,4× maior) |
| Executável Debug | `8,32 MB` (`8.727.040` bytes) | Não compilado em Debug |
| Tempo de compilação medido | Incremental `build.cmd release`: `22,16 s` (inclui UI, app e `ctest`); `build.cmd debug`: `34,40 s` | Rebuild limpo de 62 TUs do `tracktion_probe` (`--parallel 4`, `/bigobj`): `128,74 s` |
| Render offline (erro máx. / RMS) | `0` / `0` (tolerância `1e-7`) | `0` / `0` (mono, 32-bit float, 48.000 quadros, tolerância `1e-7`) |
| Callback tempo real (pico) | `0,0078125` (mono copiado) | `0,005530826` (`-3,00 dB`, lei de pan estéreo de potência igual) |
| Alocações na thread de áudio — aquecimento (4 cb) | N/A | `2` (`operator new`) + `0` (`aligned_new`) + `1` (`malloc`) |
| Alocações na thread de áudio — estável (188 cb) | `0` | `0` |
| `CriticalSection` — estável (188 cb) | `0` | `738` (~3,93 / callback) |
| `SRWLock` — estável (188 cb) | `0` | `737` (~3,92 / callback) |
| `std::mutex` — estável (188 cb) | `0` | `346` (~1,84 / callback) |
| Esperas (`WaitFor*` / `Sleep*`) — estável (188 cb) | `0` | `0` |
| Controles propositais do medidor | `11/11` (`true`) em Debug e Release | `11/11` (`true`) em Release |
| Comando `move_clip` (exec / undo / redo) | Não aplicável (barramento real é da F1-1) | `true` / `true` / `true` (`0 → 2 → 0 → 2` batidas; diffs de áudio = `0`) |
| WASAPI compartilhado (256 @ 48 kHz) | **Pendente** | **Pendente** |
| WASAPI exclusivo (256 @ 48 kHz) | **Pendente** | **Pendente** |

## Versões testadas e incompatibilidade encontrada

- **JUCE fixado no projeto (não alterado):** 9.0.7, commit `ae9ad0d7bc5f7a96d11c69b23c1560132aadb99a`.
- **Tracktion Engine ponta de `develop` em 17/12/2026 (`b17c8d41ada31c191cf23cc1387f446bb3d2f5ad`):** **não compila** com o JUCE fixado. Esse commit (*"JUCE: Updated to develop tip and moved audio readers and writers to its new sample API (#548)"*) exige `juce::ChannelsSlice` e os novos métodos `AudioFormatReader::readSampleData` / `writeSampleData`, que não existem em `ae9ad0d7`. Os erros ocorreram em `tracktion_BufferedAudioReader.h` e `tracktion_MemoryMappedFileReader.h` (`out/te.log`).
- **Tracktion Engine commit pai imediato (`7fc40718905c2e98804584831725cb39810681e5`, 17/12/2026 17:37 UTC):** **compila e executa** sem alterar o JUCE nem o código do Tracktion. Fixado em [probes/CMakeLists.txt](../../probes/CMakeLists.txt) (opção `DEEJAI_TEST_TRACKTION=OFF` por padrão) com SHA-256 `428ea858b248d2c696e245b691099eb860c7815836dab439d0c75249243df252`.
- **Observação de versão:** `VERSION.md` nesse commit declara `3.5.0`, enquanto `Engine::getVersion()` em tempo de execução ainda retorna `"Tracktion Engine v3.1.0"`.
- **Detalhe de API descoberto no teste:** em `TracktionProbe.cpp`, `setOutputToDefaultDevice(true)` roteava a faixa para o dispositivo **MIDI** padrão (fazendo o callback sair mudo). Usar `setOutputToDefaultDevice(false)` roteia para o dispositivo de áudio. O teste offline exige `callback_peak > 0.001f` para impedir que um callback mudo passe silenciosamente.

## De quem são as travas

Em uma execução separada, cada trava do callback foi atribuída a quem a pediu. São cerca de 10 por callback (os totais variam pouco entre execuções):

| Por callback | Origem |
| ---: | --- |
| 2 | `DeviceManager` do Tracktion: `std::shared_mutex` da lista do que está tocando |
| 2 | Cache de arquivos do Tracktion (`ReadWriteLock` do JUCE, que sinaliza com `std::mutex`) |
| 1 | `EditPlaybackContext::fillNextNodeBlock`, do Tracktion |
| 1 | `Edit::updateModifierTimers`, do Tracktion |
| 1 | `LiveMidiInjectingNode`, do Tracktion |
| 1 | Buffers temporários do Tracktion (`AudioScratchBuffer`) |
| 1 | `AudioDeviceManager` do JUCE, que o nosso motor também teria se usasse essa classe |
| 1 | Entrada MIDI do modo hospedado, usado neste teste |

- Cerca de 8 das 10 são do Tracktion. O tocador mínimo recebe o callback direto, sem passar pelo `AudioDeviceManager`.
- Elas podem fazer o áudio esperar: a trava do `DeviceManager` é pedida com exclusividade por outras threads. Este teste não mediu quanto isso acontece, porque nada é editado enquanto toca.

## Medidor de alocações, travas e esperas

Implementado em [Observe.h](../../probes/Observe.h) e [Observe.cpp](../../probes/Observe.cpp):

- **No Windows:** faz patch da **IAT apenas do próprio executável** (`GetModuleHandleW(nullptr)`), sem modificar DLLs externas nem usar `/FORCE:MULTIPLE`. Isso evitou o conflito `LNK2005` com `msvcprt.lib` ao interceptar `_Mtx_lock` / `_Mtx_trylock`.
- **Alocações:** sobrecargas de `operator new` e `operator new[]` (simples, alinhado e `nothrow`) com `delete` correspondente, mais `malloc`, `calloc` e `realloc` importados pelo executável.
- **Travas e esperas (Windows):** `EnterCriticalSection`, `TryEnterCriticalSection`, `AcquireSRWLockExclusive`, `AcquireSRWLockShared`, `TryAcquireSRWLockExclusive`, `TryAcquireSRWLockShared`, `_Mtx_lock`, `_Mtx_trylock`, `WaitForSingleObject`, `WaitForSingleObjectEx`, `WaitForMultipleObjects`, `WaitForMultipleObjectsEx`, `Sleep`, `SleepEx`, `SleepConditionVariableCS` e `SleepConditionVariableSRW`.
- **Controles propositais (todos `true` nos 3 binários testados):** `new`, `new_array`, `aligned_new`, `nothrow_new`, `malloc_direct`, `critical_section_enter`, `critical_section_try_enter`, `std_mutex_lock`, `std_mutex_try_lock`, `srw_or_rwlock` e `waits`.
- **No Linux:** usa `-Wl,--wrap=...` para `pthread_mutex_lock/trylock`, `pthread_rwlock_rdlock/wrlock/tryrdlock/trywrlock`, `pthread_cond_wait/timedwait`, `sem_wait/trywait`, `malloc`, `calloc`, `realloc` e `posix_memalign`. Ainda não foi executado localmente (verificação fica para a CI Linux).

### O que o medidor NÃO enxerga

"Zero alocações / zero travas" vale **somente** para o que a tabela acima cobre. Ficam fora do alcance:

1. Chamadas feitas internamente dentro de DLLs externas (`ucrtbase.dll`, `msvcp140.dll`, `kernel32.dll`, `ntdll.dll`, driver WASAPI).
2. Alocações diretas de baixo nível (`HeapAlloc`, `VirtualAlloc`, `mmap`).
3. Espera ativa (`juce::SpinLock`, laços com `std::atomic`). Tracktion usa `SpinLock` em 28 arquivos.
4. `WaitOnAddress` / futex, chamadas de sistema diretas e E/S de arquivo ou rede.
5. Threads auxiliares além da thread que executa o callback (`activeCounts` é `thread_local`). O `tracktion_graph` pode distribuir trabalho para threads secundárias.

## `getXRunCount()` e medição de falhas no WASAPI

Conferido no código do JUCE fixado (`modules/juce_audio_devices/native/juce_WASAPI_windows.cpp`):

- Linha 1369: `getXRunCount()` retorna `inputDevice != nullptr ? inputDevice->xruns : -1`.
- Linhas 1024–1025: `xruns` só é incrementado na **captura de entrada** quando `AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY` aparece.
- **Conclusão:** no WASAPI do JUCE, `getXRunCount()` **não conta underruns de saída** e sempre retorna `-1` quando o dispositivo abre só para saída.

Por isso, [Wasapi.h](../../probes/Wasapi.h) mantém `driver_xruns_input` rotulado explicitamente como somente entrada (`null` quando indisponível) e adiciona métricas de **intervalo e duração do callback** pré-alocadas em memória (zero alocação na thread de áudio, com `steady_clock::now()` fora da janela de `activeCounts`):

- `interval_min/p50/p95/p99/max_ms`: distribuição do tempo entre chamadas consecutivas do callback.
- `callback_gaps_over_1_5x`: intervalos acima de `1,5 × expected_block_ms` (sinal de atraso ou engasgo do agendamento).
- `late_callbacks_over_2x`: intervalos acima de `2,0 × expected_block_ms` (perda provável de um prazo inteiro de buffer).
- `render_p50/p95/p99/max_ms` e `overrun_callbacks`: tempo gasto dentro do callback do motor e quantas vezes ultrapassou `expected_block_ms`.

Esses números medem **atrasos de agendamento e estouros de orçamento no callback**, mas não substituem detecção acústica de estalos no alto-falante (que depende de teste auditivo de Ricardo ou análise de loopback).

## Teste de comando e desfazer sobre o Tracktion (critério 6)

Em [TracktionProbe.cpp](../../probes/TracktionProbe.cpp), um `MoveClipCommand` mínimo (validando posição finita `>= 0`, convertendo batidas para segundos pelo `TempoSequence` e abrindo transação no `Edit::getUndoManager()`) foi executado sobre um clipe de 1 s a 120 BPM:

- Posição inicial: `0` batidas → renderização de 2 s salva como referência.
- Após `execute(targetBeats = 2.0)`: posição `2` batidas (`1,0 s`); primeira metade muda (`peak = 0`); segunda metade bate com o WAV original (`max_error = 0`).
- Após `undo()`: posição `0` batidas; diferença contra o render inicial = `0`.
- Após `redo()`: posição `2` batidas; diferença contra o render movido = `0`.

## Custo de adaptar ao `projeto.json`

| Aspecto | Motor próprio | Tracktion Engine |
| --- | --- | --- |
| Modelo de dados | Nasce alinhado ao `projeto.json` (UUIDs, batidas, amostras, dB, pan) | Modelo próprio em `juce::ValueTree`/XML (`Edit`, `EditItemID`, `TimePosition` em segundos). Exige camada de sincronização bidirecional e conversão de unidades |
| Barramento de comandos / desfazer | Único (`UndoManager` do projeto, sem limite de passos) | Dois históricos se não for unificado: nosso barramento precisa orquestrar/espelhar o `Edit::getUndoManager()` (ou reconstruir o `Edit` a partir de snapshots) |
| Mídias e cache | Nosso importador FFmpeg e cache por SHA-256 | Mantém `AudioFileManager`, proxies e arquivos temporários próprios; exige `PropertyStorage` isolado |
| RNF-02 (thread de áudio sem travas/alocação) | Controle total desde a F1-5 | Já apresenta travas recorrentes (`CriticalSection`, `SRWLock`, `std::mutex`) e alocação no cold start mesmo com 1 clipe e 0 plugins |
| Manutenção e atualização | Todo bug de DSP/transporte é nosso | Dependência grande (~72,5 MB), sem PRs externos aceitos no GitHub deles, e a ponta de `develop` já quebrou contra o JUCE 9.0.7 fixado |
| Funcionalidades prontas (fases 1, 3 e 4) | Tudo a implementar (F1-5 a F1-8, automação, time-stretch, VST3, MIDI) | Grande parte já pronta e testada em produção (Waveform) |

## Riscos e recomendação

**Principais riscos:**
- **Adotar Tracktion:** viola o RNF-02 literalmente (travas em todo callback mesmo sem plugins); acopla o projeto a um commit não lançado que acompanha `develop` do JUCE (não tags estáveis); aumenta o executável em ~10× e exige camada de tradução permanente entre `projeto.json` e `Edit`.
- **Motor próprio:** exige implementar transporte, mixer, efeitos, automação, time-stretch, MIDI e hospedagem VST3 (mais tempo de desenvolvimento e risco de bugs de DSP).

**Recomendação provisória (aguardando WASAPI real):**
**Manter o motor próprio planejado para a fase 1**, com escopo enxuto e aderente ao `projeto.json` e ao RNF-02 (zero travas e zero alocações na thread de áudio), reavaliando bibliotecas pontuais só onde o esforço for alto (ex.: Rubber Band/Signalsmith para time-stretch na fase 3A). O Tracktion só compensa se Ricardo aceitar **relaxar explicitamente o RNF-02** (tolerando `CriticalSection`/`SRWLock`/`std::mutex` não contencionados no callback) e fixar uma dupla de commits JUCE + Tracktion para evitar quebras.

## Medições pendentes com a placa de som

Nenhum dispositivo de áudio real foi aberto neste trabalho. O comando único abaixo mede WASAPI compartilhado e exclusivo (256 amostras @ 48 kHz) para os dois motores, com sinal limitado a **-40,92 dBFS** (`0,009`), **8 s por modo** (~32 s de captura, teto total rígido de **120 s**), captação **somente em RAM**, **sem nome de dispositivo** no JSON e compatível com ausência de cabo loopback (`loopback_roundtrip_frames` e `loopback_roundtrip_ms` ficam `null`):

```powershell
.\probes\run-wasapi.ps1
```

Saída padrão: `docs/relatorios/dados/f0-4-wasapi.json`. O script valida que os executáveis `out\wr\probes\audio_probe.exe` e `out\te\probes\tracktion_probe.exe` existem e aborta se detectar caminho pessoal no JSON.

Após executar (combinado com Ricardo), preencher as duas linhas pendentes na tabela acima (latência informada pelo driver separada da medida por loopback, taxa/buffer efetivamente aceitos, intervalos/atrasos do callback, `driver_xruns_input` e contadores da thread de áudio em execução real) e abrir o pull request.

## O que não foi verificado

1. Execução real em WASAPI compartilhado e exclusivo (reservada para Claude + Ricardo).
2. Build e testes no Linux com Clang e `-Wl,--wrap=...` (rodará na CI).
3. Checagem de formatação com **`clang-format-18`** exato (localmente foi usado `clang-format` 23.1.7; o estilo em `.clang-format` é `Microsoft` / LF).
4. Desempenho sob carga de 32 faixas com 4 efeitos (escopo da F1-13 / RNF-03) e execução do `tracktion_probe` em Debug.
