# Tracktion Engine com correções do deejAi

O deejAi usa o Tracktion Engine no commit `7fc40718905c2e98804584831725cb39810681e5` (SHA-256 `428ea858b248d2c696e245b691099eb860c7815836dab439d0c75249243df252`), compatível com o JUCE 9.0.7 fixado na raiz do projeto ([ADR 0003](../../docs/adr/0003-tracktion-engine.md)).

O arquivo [CMakeLists.txt](CMakeLists.txt) baixa a fonte original em `out/<config>/_deps/tracktion-src` (sem alterá-la), cria uma cópia em `out/<config>/tracktion_patched` e aplica os arquivos `patches/NNNN-nome.patch` em ordem numérica com `git apply`. Finais de linha LF e CRLF são normalizados na cópia antes da aplicação. Se algum patch não encaixar, a configuração para com erro.

Reconfigurar sem mudar patches reaproveita a cópia já corrigida. Acrescentar, alterar ou remover um patch invalida o carimbo (`tracktion_patched.stamp`) e refaz a árvore a partir do original.

O alvo estático `deejai_tracktion` compila os módulos do Tracktion uma única vez para todos os executáveis que dependem dele.

## Tabela de patches

| Patch | Motivo | Teste que cobre | Relatado ao projeto original |
| --- | --- | --- | --- |
| [0001-evita-releasefile-sem-mudanca.patch](patches/0001-evita-releasefile-sem-mudanca.patch) | `AudioClipBase::timerCallback()` chamava `releaseFile (newProxy)` mesmo quando o arquivo não mudava, fechando o leitor em cache de outros clipes que usam o mesmo arquivo (ou do próprio proxy de time-stretch ao mover o clipe que toca; proxies de time-stretch incluem `clip.itemID`, enquanto proxies de formato comprimido são compartilhados) e causando corte de som. Troca por `checkFileForChanges (newProxy)` para só liberar e atualizar quando o arquivo realmente mudou. | `tracktion.patches` ([TracktionPatchTests.cpp](../../probes/TracktionPatchTests.cpp)) e prova de carga `load_probe` | Não relatado |
| [0002-transporte-hospedado.patch](patches/0002-transporte-hospedado.patch) | Permite ao motor hospedado substituir o fade que apaga o início de um ataque no salto (#57) e conhecer a posição real do bloco. | `audio.hosted`, casos `[transport]` e `[blocks]` em [PlaybackTests.cpp](../../audio/PlaybackTests.cpp) | Não relatado |
| [0003-troca-de-grafo-sem-perder-bloco.patch](patches/0003-troca-de-grafo-sem-perder-bloco.patch) | A cada edição que muda clipes ou faixas, `createThreads()` pegava a trava do processamento mesmo sem threads para criar. Um bloco de áudio que chegasse nesse instante saía inteiro em silêncio (#183). Cópia da correção `8c2c9f93` do Tracktion (PR #527). | `tracktion.patches`, caso `[patch0003]` em [TracktionPatchTests.cpp](../../probes/TracktionPatchTests.cpp) | Já corrigido lá, no ramo `feature/v3.6` |
| [0004-cache-miniaturas-sob-demanda.patch](patches/0004-cache-miniaturas-sob-demanda.patch) | `AudioFileManager` criava `TracktionThumbnailCache` no construtor, iniciando uma `TimeSliceThread` em `Thread::Priority::low` mesmo sem uso no app. Ao destruir o `Engine` sob carga de CPU no Windows, `~TimeSliceThread()` estourava `stopThread(2000)` e chamava `TerminateThread()`, podendo vazar o Windows Loader Lock (`LdrpLoaderLock`) e travar o encerramento das threads seguintes (#397). Passa a criar o cache sob demanda em `getAudioThumbnailCache()`. | `tracktion.patches`, casos `[patch0004]` em [TracktionPatchTests.cpp](../../probes/TracktionPatchTests.cpp) | Não relatado |
| [0005-no-processado-uma-vez-por-bloco.patch](patches/0005-no-processado-uma-vez-por-bloco.patch) | Um worker que o sistema para entre ver que há nós na fila e retirar um continua já no bloco seguinte, com a fila ainda sendo enchida, e o nó que depende do que ele retirou era enfileirado duas vezes. O mesmo nó era processado duas vezes no bloco, até em duas threads, e a contagem de retenções ficava errada, com a asserção `retainCount.load() > 0` em debug (#562). Agora só entram na fila, no começo do bloco, os nós sem entradas. | `tracktion.patches`, caso `[patch0005]` em [TracktionPatchTests.cpp](../../probes/TracktionPatchTests.cpp) | Não relatado |

## Limite conhecido do patch 0001

O Tracktion só percebe que um arquivo foi trocado no disco pela data de modificação. Se outro programa trocar a mídia e mantiver a data, o áudio antigo continua tocando. Sem o patch, mover um clipe atualizava o arquivo por acaso. Quem troca ou detecta a troca de uma mídia no deejAi precisa chamar `AudioFileManager::releaseFile()`; o `hash` guardado no projeto serve para detectar.

## Patches experimentais (`experimental/v3.6/`)

A pasta `experimental/v3.6/` guarda commits de time-stretch, reamostragem e troca de grafo trazidos do ramo `feature/v3.6` do Tracktion exclusivamente para a avaliação de risco F1-14. Eles ficam **desligados por padrão** e não entram no build normal nem no `ctest`. O `0105`, citado no [relatório da F1-14](../../docs/relatorios/f1-14-time-stretch.md), virou o patch `0003` e não está mais aqui. Para compilar com eles:

```powershell
cmake --preset windows-release -DDEEJAI_TRACKTION_EXPERIMENTAL_V36_PATCHES=ON
```

## Como acrescentar uma correção

1. Escreva primeiro um teste em `probes/TracktionPatchTests.cpp` (ou na suíte pertinente) que falhe sem a correção.
2. Gere o patch relativo à raiz do repositório do Tracktion (caminhos `a/modules/...` e `b/modules/...`), com o próximo número de quatro dígitos em `patches/NNNN-descricao-curta.patch`.
3. Explique o motivo em português no topo do arquivo `.patch`, antes das linhas `--- a/...`.
4. Atualize a tabela acima e recompile em Debug e Release (`.\build.cmd debug` e `.\build.cmd release`).
5. Confirme que o teste falha sem o patch e passa com ele.

## Versão travada

Não acompanhamos as versões novas do Tracktion ([ADR 0007](../../docs/adr/0007-tracktion-travado.md)). Trocar o commit exige uma decisão nova do dono do projeto.

Se o Tracktion já corrigiu um defeito que nos afeta, traga só aquela correção como um patch nosso, seguindo os passos acima e citando o commit de origem no topo do arquivo.

Se o dono do projeto decidir trocar o commit:

1. Atualize `DEEJAI_TRACKTION_COMMIT` e `DEEJAI_TRACKTION_SHA256` em [CMakeLists.txt](CMakeLists.txt) e em [THIRD_PARTY.md](../../THIRD_PARTY.md).
2. Reconfigure em Debug e Release e verifique se todos os patches ainda encaixam; remova ou adapte os que já tiverem sido corrigidos ou mudado de contexto.
3. Rode `ctest` em Debug e Release e repita a prova de carga `load_probe` (veja [docs/relatorios/f0-4-carga.md](../../docs/relatorios/f0-4-carga.md)).
4. Confira se alguma biblioteca embutida em `modules/` mudou de versão ou licença e atualize [THIRD_PARTY.md](../../THIRD_PARTY.md).
