# Persistência e sessão de projeto (`storage/`)

Este módulo implementa a criação, abertura, salvamento, salvamento como, recuperação de backup e autosave de projetos do deejAi (RF-01 e RNF-07), mantendo toda a E/S fora da thread de áudio (RNF-02) e da thread de mensagens.

## Estrutura da pasta do projeto

```text
MeuProjeto/
  projeto.json        estado completo do projeto em UTF-8 indentado
  media/              arquivos de áudio importados (relativos ao projeto)
  stems/              stems gerados (vão junto quando dá, sem impedir o salvamento)
  cache/analise/      análises das músicas (vão junto em "Salvar como")
  cache/espectro/     barras do visualizador (vão junto em "Salvar como")
  cache/velocidade/   músicas preparadas em outra velocidade (não copiadas em "Salvar como")
  cache/mashup/       mashup sendo montado (não copiado em "Salvar como" e apagado quando o projeto abre)
  backups/            autosaves com data UTC (não copiados em "Salvar como")
```

## Formato do `projeto.json`

- **Codificação e layout:** UTF-8 sem BOM, indentado com 2 espaços, quebras de linha LF (`\n`) e chaves ordenadas de forma determinística (`std::map`). Reaproveita integralmente o leitor, o codificador e a validação de esquema de `contract/` (`Json`, `Snapshot`, `Validation` e `v1.schema.json`).
- **Limite de tamanho (leitura e escrita):** até **64 MiB** (`kMaxProjectFileBytes`), separado do limite de 1 MiB dos pedidos do contrato. O limite é conferido tanto ao ler quanto no texto final serializado ao criar, salvar, salvar como ou fazer autosave (`FileTooLarge`), impedindo gravar um arquivo que depois não abriria.
- **Precisão numérica:** inteiros fora do intervalo seguro de JSON (`[-(2^53 - 1), 2^53 - 1]`, ou `9007199254740991`) e números não finitos são recusados ao salvar com `UnrepresentableValue`, sem arredondamento silencioso.
- **Versões e campos desconhecidos:**
  - `formatVersion` é conferido antes da validação do esquema v1.
  - Versão maior que a conhecida (`formatVersion > 1`) falha com `UnsupportedFormatVersion` e não altera nada na pasta.
  - Versões antigas passam por uma cadeia de migração (`v -> v + 1`), preparada para crescer quando surgirem versões novas.
  - Qualquer campo desconhecido é recusado com `UnknownField`, evitando perda silenciosa de dados ao salvar de volta.
- **Automação:** `automation` é opcional na faixa e no master e só é gravado quando há curva. Uma curva sem pontos, fora da ordem de batida, com batida ou parâmetro repetido, com mais de nove casas decimais, com valor fora dos limites ou de um efeito que não é um EQ do mesmo canal é recusada com `ModelValidationFailed`, e a mensagem diz em que canal ela está. Exceção: a partir da batida 4.194.304 (2²²), o modelo não arredonda, e a batida é aceita com as casas que tiver.
- **Velocidade do clipe:** `stretch` é opcional no clipe e só é gravado quando a velocidade não é 1. Um `speed` fora de 2/3 a 3/2 é recusado com `SchemaViolation`. `formatVersion` continua 1, como na automação: projeto sem o campo abre e é gravado igual, e uma versão do app sem ele recusa o projeto com `UnknownField`, em vez de tocá-lo na velocidade errada.
- **Tom do clipe:** `pitchSemitones` é opcional no clipe e só é gravado quando não é 0. Um valor que não é inteiro ou está fora de -2 a 2 é recusado com `SchemaViolation`. `formatVersion` continua 1: projeto sem o campo abre e é gravado igual, e uma versão do app sem ele recusa o projeto com `UnknownField`.
- **Volume das partes do clipe:** `stemLevels` é opcional no clipe e só é gravado quando alguma parte tem pontos. Parte desconhecida é recusada com `UnknownField`; `sample` negativo ou fracionário e `db` fora de -120 a 12 são recusados com `SchemaViolation` com o caminho do campo. Ponto fora da mídia, fora de ordem, repetido ou além de 1024 por parte é recusado com `ModelValidationFailed`, e a mensagem traz `Clip <id>` e o nome da parte (`stemLevels.<parte>`). `formatVersion` continua 1: projeto sem o campo abre e é gravado igual, e uma versão do app sem ele recusa o projeto com `UnknownField`.
- **Receita do mashup:** `mashup` é opcional na mídia e só existe nos mashups que o app fez depois de o campo ser criado. Campo que falta, tipo errado, velocidade, semitons ou volume fora dos limites são recusados com `SchemaViolation`. Um trecho que não cabe na música dele é recusado com `ModelValidationFailed`, e a mensagem traz o id da mídia do mashup. A música pode não estar no projeto. `formatVersion` continua 1: projeto sem receita abre e é gravado igual, e uma versão do app sem o campo recusa o projeto com `UnknownField`.
- **Ficha da transição:** `transitions` é opcional no projeto e só é gravado quando há alguma ficha. Um `type` desconhecido é recusado com `SchemaViolation`. Id repetido, clipe que não existe, dois lados iguais, duração que o tipo não aceita ou duas fichas do mesmo lado de um clipe são recusados com `ModelValidationFailed`, e a mensagem traz o id da ficha. `formatVersion` continua 1: projeto sem fichas abre e é gravado igual, e uma versão do app sem o campo recusa o projeto com `UnknownField`.
- **Modo aleatório da Sala.** O formato 1 só grava `queueShuffle` quando vale `true`, mesmo que a fila esteja vazia. O campo ausente ou `false` indica modo desligado. Outro tipo resulta em `SchemaViolation` no caminho `queueShuffle`. A ordem continua em `queue`. O projeto não guarda a semente do sorteio.
- **Fila da Sala:** `queue` é opcional no projeto e só é gravada quando há alguma música. Falta de campo ou tipo errado é recusado com `SchemaViolation`, e o caminho diz a posição, como `queue[1].fileName`. Id repetido, nome com pasta, mídia ou clipe que não existe, clipe de outra mídia, clipe em duas entradas ou `replacesEntryId` que aponta para fora da fila, para a própria entrada, para uma já substituída ou em círculo são recusados com `ModelValidationFailed`, e a mensagem traz o id da entrada. `formatVersion` continua 1: projeto sem fila abre e é gravado igual, e uma versão do app sem o campo recusa o projeto com `UnknownField`.
- **Validação e reconstrução do motor:** a validação completa do modelo (incluindo detecção linear `O(N)` de ciclos entre barramentos, UUIDs únicos, referências, faixas, parâmetros de efeito e trechos dentro da mídia) roda uma única vez na thread de E/S via `CommandBus::validateSnapshotForLoad`; a thread de mensagens hidrata o `ValueTree` diretamente por `CommandBus::fromValidatedSnapshot`, com o desfazer vazio e preservando fades maiores que a duração do clipe.

## Escrita segura e garantias de troca atômica

Cada gravação de `projeto.json` e de autosave segue etapas explícitas (`AtomicFile.cpp`):

1. Cria um arquivo temporário exclusivo na **mesma pasta** do destino, com o padrão `.{alvo}.deejai-{32 hex}.tmp`.
2. Grava todos os bytes em laço, conferindo a contagem gravada.
3. Força a descida para o disco (`FlushFileBuffers` no Windows; `fsync` no POSIX) e confere o fechamento do descritor.
4. Confere o tamanho do temporário fechado em disco antes da publicação.
5. Publica atomicamente no mesmo volume, com dois modos:
   - **Substituição (`ReplaceExisting`, usado em `saveProject`):**
     - **Windows:** `MoveFileExW(temp, destino, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)` em vez de `juce::File::replaceFileIn` e `ReplaceFileW`. Segundo a documentação da Microsoft, `ReplaceFileW` executa vários passos internos e pode falhar com `ERROR_UNABLE_TO_MOVE_REPLACEMENT` (1176) ou `ERROR_UNABLE_TO_MOVE_REPLACEMENT_2` (1177) depois de já ter movido o arquivo original, podendo deixar a pasta sem `projeto.json`. Em erros transitórios de bloqueio por antivírus ou sincronizadores (`ERROR_SHARING_VIOLATION`, `ERROR_ACCESS_DENIED`, `ERROR_LOCK_VIOLATION`, `ERROR_USER_MAPPED_FILE`), tenta novamente com recuo curto exponencial e, se persistir, remove o temporário e mantém o original intacto.
     - **Linux/POSIX:** abre o diretório pai (`O_RDONLY | O_DIRECTORY`) **antes** da troca (se falhar, aborta sem tocar no destino), executa `rename()` direto (sem o fallback não atômico de cópia de `juce::File::moveInternal`) e faz `fsync()` no diretório pai. Se o `fsync()` do diretório falhar *depois* de `rename()` já ter colocado o arquivo novo no lugar, devolve `SwapCompletedWithoutDirSync` para distinguir explicitamente de uma falha pré-troca.
   - **Publicação sem sobrescrever (`FailIfExists`, usado em `createProject`, `saveProjectAs` e autosave):**
     - **Windows:** `MoveFileExW(temp, destino, MOVEFILE_WRITE_THROUGH)` **sem** `MOVEFILE_REPLACE_EXISTING`, falhando atomicamente com `TargetNotEmpty` se um `projeto.json` surgiu durante a operação.
     - **Linux/POSIX:** usa `link()` + `unlink()` (atômico, falha com `EEXIST` -> `TargetNotEmpty`). Em sistemas de arquivos sem suporte a hard link (`EPERM`/`EOPNOTSUPP`/`ENOTSUP`, como FAT32/exFAT), tenta `renameat2(..., RENAME_NOREPLACE)` no Linux; se também não houver suporte do sistema de arquivos, falha com `IoError`, porque conferir antes e trocar depois poderia apagar um arquivo criado nesse intervalo.

**Limpeza de temporários abandonados:** reconhece apenas arquivos regulares que sigam exatamente `.{alvo}.deejai-{32 hex}.tmp`, `.autosave-AAAAMMDD-HHMMSS-mmm.json.deejai-{32 hex}.tmp` ou `.deejai-media-{32 hex}.tmp` (usado por `atomicCopyFile` ao copiar mídias para `media/` e `stems/` sem nunca deixar arquivo truncado no caminho final), e só remove arquivos mais antigos que a idade mínima (`kDefaultTempCleanupMinAge = 10 min`, configurável em testes) para nunca apagar o temporário ativo de outra sessão na etapa `Swap`.

**Limites das garantias:** a persistência em queda de energia real depende também do sistema de arquivos e de o hardware/controlador de disco honrar o flush.

## Duas cópias do deejAi e o mesmo projeto

Duas proteções diferentes evitam que uma pessoa perca o trabalho da outra (#43). A primeira impede abrir o projeto duas vezes no mesmo computador. A segunda vale sempre, inclusive entre computadores.

### Projeto em uso (`ProjectInUse`)

- Uma pasta de projeto fica aberta em uma sessão por vez, em todo o computador. A segunda cópia não abre, não cria e não salva ali, e não toca em nada da pasta. O projeto que ela já tinha aberto continua como estava.
- O bloqueio (`FolderLock.cpp`) existe só na memória do sistema operacional, nunca em arquivo. Por isso ele some sozinho quando o programa fecha, cai ou o computador desliga, e um sincronizador não tem o que copiar nem o que travar.
  - **Windows:** um mutex com nome no espaço `Global\`. O nome vem da identidade da pasta no disco (volume e índice de 128 bits), e não do caminho. Existir o nome já quer dizer "em uso", inclusive se outra conta do Windows o criou.
  - **Linux:** `flock()` na própria pasta. Programas filhos não herdam o bloqueio (`O_CLOEXEC`).
- Maiúsculas, `..`, links e junções levam à mesma pasta e por isso ao mesmo bloqueio. Um caminho de rede para uma pasta deste computador também, desde que o servidor informe a identidade dela.
- A sessão pega o bloqueio antes de ler ou criar o projeto. Ela só solta o anterior depois que o novo abriu de verdade, e nunca antes de terminar as gravações pendentes.
- **Pasta que não aceita bloqueio**, ou que não tem identidade confiável, como em alguns discos de rede: o projeto abre assim mesmo, porque recusar deixaria a pessoa sem acesso ao próprio trabalho. A proteção que resta é a comparação ao salvar.
- Se a pasta aberta foi movida e outro projeto, aberto em outra cópia, tomou o lugar dela, salvar e autosave falham com `ProjectInUse`, mesmo com `Overwrite`.

### Arquivo mudado por fora (`ProjectChangedOnDisk`)

- Antes de trocar o `projeto.json`, `saveProject` lê o arquivo inteiro e compara com o último conteúdo que esta sessão leu ou gravou. Data e tamanho não contam: uma data nova não é mudança, e uma mudança com o mesmo tamanho e a mesma data é percebida.
- Se o conteúdo mudou, nada é gravado e o projeto continua com alterações não salvas. Quem chama pode salvar em outra pasta, abrir de novo para ficar com a outra versão ou chamar `saveProject(ExternalChangePolicy::Overwrite)`, só depois de a pessoa confirmar.
- Se o arquivo sumiu, ele é gravado de novo, porque não há versão de ninguém para perder. Se outro arquivo aparecer antes da troca, a gravação falha com `ProjectChangedOnDisk`.
- Se não der para ler o arquivo, a gravação falha com o erro da leitura, sem sobrescrever.
- O autosave continua gravando em `backups/`, mas não apaga nenhum backup enquanto o `projeto.json` não for o desta sessão. O limite de 20 volta quando a pessoa resolve.

### Limites

- O bloqueio não alcança outro computador. Em pasta de rede ou sincronizada, os dois abrem o projeto, e quem salvar por último recebe `ProjectChangedOnDisk` se a mudança do outro já tiver chegado a este disco. Se os dois salvarem antes de sincronizar, cada um tem a sua versão, e quem decide é o sincronizador.
- Entre a última comparação e a troca do arquivo sobra um instante em que outro programa pode gravar sem ser percebido. A comparação é a última coisa feita antes de cada tentativa de troca, mas nem o Windows nem o Linux oferecem "troque só se ainda for igual".
- A outra cópia só é notada por mudar o `projeto.json`. Em dois computadores, enquanto ela só fizer autosave, os backups dela contam no limite de 20.

## Pasta de um projeto que ainda não foi salvo

Enquanto a pessoa não salva, as músicas e os caches ficam em uma pasta provisória com o id do projeto no nome, dentro de `deejAi/Projects` (na pasta local do usuário no Windows, `LocalAppData`, para não sincronizar entre computadores; pastas que sobraram na pasta antiga em `Roaming` ainda são varridas para recuperação e limpas com as mesmas regras seguras até ficarem vazias). `SessionFolder` cria essa pasta e a mantém bloqueada, como a de um projeto aberto. Ela só recebe esse nome depois de bloqueada, para que outra janela do app nunca a confunda com uma antiga. Em uma thread própria, apaga as que sobraram de outras vezes em que o app abriu ([ADR 0010](../docs/adr/0010-fila-da-sala.md)).

Um engano aqui apagaria algo da pessoa. Por isso, a pasta só é apagada se passar em tudo:

- O nome é um UUID, e ela é uma pasta de verdade, não um link ou uma junção.
- Ninguém a está usando. Em um disco que não sabe responder isso, ela fica.
- Dentro dela só há `media/`, `stems/`, `cache/` ou um `backups/` sem mixagem recuperável (vazio ou cuja cópia válida mais recente não tem músicas, sem arquivos estranhos). Um `projeto.json`, uma cópia recuperável com músicas, backups todos ilegíveis ou qualquer outro arquivo faz a pasta ficar inteira.

Um link ou uma junção dentro da pasta sai sem que nada mude no lugar para onde leva. O que não der para apagar fica para a próxima vez.

### Cópias automáticas e recuperação da pasta provisória (#236)

- `setUnsavedFolder(dir, lock)` recebe a trava já obtida por `SessionFolder::lock()` para que a sessão grave cópias automáticas em `dir/backups/` a cada 2 minutos (com limite de 20 cópias) sem travar a thread de mensagens e sem colidir com a própria trava. Sem a trava, a sessão não grava cópias na pasta provisória (nem por `pollAutosave()`, nem por `flushUnsavedAutosave()`).
- `flushUnsavedAutosave()` enfileira uma última cópia na fila FIFO de E/S (pode ser chamada mais de uma vez com a sessão aberta, sem gravar cópia repetida se nada mudou desde a última).
- `"Não salvar"` (`declineCopies()`) e o primeiro salvamento (`saveProjectAs()`) apagam apenas as cópias e temporários do deejAi dentro de `backups/` da pasta provisória e removem `backups/` se ficar vazio, permitindo que a próxima limpeza remova a pasta inteira.
- `findRecoverableMixes()` varre pastas UUID destravadas sem `projeto.json`, ordena da mais recente para a mais antiga pelo nome UTC (`autosave-AAAAMMDD-HHMMSS-mmm.json`, sem depender apenas da data do arquivo), ignora mixagens vazias e pula cópias estragadas até a mais nova válida.
- `recoverUnsavedMix()` trava a pasta uma única vez na thread de E/S, carrega a cópia válida mais nova mantendo a mesma trava na sessão (sem soltar e pegar de novo) para que novas cópias continuem na mesma pasta; se falhar, não altera nada no disco.
- `deleteRecoverableMix()` exige pasta UUID travada, sem `projeto.json` e sem arquivos ou atalhos estranhos; apaga primeiro `backups/` e depois o resto da pasta, para que uma queda no meio não deixe uma mixagem sem músicas na lista.

### O primeiro salvamento e as trocas de pasta

`setUnsavedFolder()` diz à sessão qual é a pasta provisória. `files()` diz onde está cada arquivo do projeto, e quem lê ou grava mídia pergunta a ele em vez de guardar um caminho.

- **Quem já estava em uma pasta continua sendo lido de lá**, mesmo depois de "Salvar como". Trocar o arquivo de uma música que toca corta o som por um instante. Só os arquivos novos vão para a pasta nova. Por isso a pasta provisória fica inteira até a pessoa começar um projeto novo ou abrir o app de novo.
- **O primeiro salvamento leva só as músicas que o projeto usa.** As que saíram da fila e as que ainda estão sendo gravadas ficam para trás. Já o "Salvar como" de um projeto salvo leva tudo o que houver em `media/` e `stems/`, porque ali pode haver arquivos da pessoa.
- **Partes separadas (`stems/`):** refazê-las leva minutos, então vão junto, mas são cache e nunca impedem salvar (#445, #489).
  - Vão depois do `projeto.json` e só das músicas que estão na fila ou tocam na mixagem. `Options::stemsFolderOf` diz qual pasta é de cada música. As dos trechos têm o mesmo nome seguido do início e do fim, e vão junto (#537). Quem lê o nome é a mesma função do cache (`core/StemsFolder.h`), então o que ele não reconhece fica para trás. Isso exige ler o WAV inteiro, então só acontece quando há algo a levar, e uma vez por música.
  - Cada pasta é copiada com um nome provisório e só ganha o nome certo quando está inteira. Se a música sair do cache no meio da cópia, ou o disco encher, ela não aparece no destino e o salvamento termina bem.
  - O próximo salvamento tenta de novo o que faltou e traz o que terminou de ser separado na pasta anterior. O que o limite do cache já tirou do projeto não volta.
  - O salvamento só termina depois dessa cópia, na thread de E/S. São cerca de 45 MB e 0,4 s a mais por música separada de 4 minutos, em um SSD. A maior parte é a leitura do WAV.
  - Se o projeto usa um arquivo de `stems/` como música, ele segue a regra das músicas: sem ele, salvar falha.
- **Música que chegou atrasada:** a que estava sendo lida durante o salvamento termina na pasta anterior. Salvar e a cópia automática a trazem antes de gravar o projeto. Se ela não couber no disco, salvar falha e nada muda; a cópia automática grava o resto assim mesmo.
- **Ordem e disco:** cada música é gravada de verdade no disco antes do `projeto.json`, que é sempre o último. A cópia usa a prioridade normal: com uma análise rodando em um computador de 4 núcleos, a prioridade baixa levava de 21 a 65 segundos por música, contra 1 a 3.
- **Caches pequenos e demorados de refazer** (`kSavedCacheSubdirs`): são copiados depois do `projeto.json`, e uma falha ali não derruba o salvamento, porque só custa refazer.
- **A pasta escolhida sumiu** (por exemplo, um pendrive retirado): salvar falha, e "Salvar como" funciona se todas as músicas ainda estiverem nas pastas anteriores.
- **Caminho longo demais no Windows:** o armazenamento grava além de 260 letras, mas o motor de som não abre esses arquivos, e as músicas ficariam mudas. Por isso o app (`ProjectSaver`) recusa a pasta antes de criar qualquer coisa. A conta usa o maior caminho que o projeto pode criar ali, que é o de uma música em outra velocidade, ou o de uma música do projeto com nome ainda maior. Sem nomes assim, a pasta pode ter até 154 letras, contadas em unidades UTF-16. Salvar onde o projeto já está nunca é recusado por isso. Abrir usa a mesma conta, e a pessoa lê que precisa mover a pasta.

**Limite:** o bloqueio não alcança outro computador. No Windows, as pastas provisórias ficam em `LocalAppData` (local desta máquina); já em ambientes que redirecionam a pasta de dados do usuário para um servidor de rede compartilhado entre dois computadores abertos ao mesmo tempo, o segundo a abrir ainda pode limpar o que o primeiro criou. Os arquivos originais das músicas não mudam.

## Sessão, exclusividade, "Salvar como", links/junções e autosave

- **Uma função de E/S por operação:** as versões síncronas e assíncronas de criar, abrir, recuperar backup, salvar e salvar como compartilham a mesma implementação de disco.
- **Operações exclusivas:** criar, abrir, recuperar backup e salvar como não podem sobrepor outras operações. Enquanto uma delas está pendente, qualquer outra chamada (inclusive salvar) falha imediatamente com `OperationPending` sem alterar nada, e `pollAutosave()` devolve `false` sem perder o prazo de 2 minutos.
- **Abrir em duas etapas**, para trocar de projeto com a música tocando (#117). O app precisa desmontar o que usa o projeto aberto antes de trocar, e só pode fazer isso depois de saber que o outro abre.
  1. `loadProjectAsync()` lê, valida e bloqueia a outra pasta sem mudar nada nela, nem limpar temporários. Enquanto isso, o projeto aberto segue normal: dá para editar e salvar. Se a leitura falhar, nada mudou. Além dos erros de abrir, `AlreadyOpen` diz que a pasta é a do projeto aberto, e `InvalidPath`, que não há projeto nela. `UnfinishedSave` diz que a `media/` dela tem músicas trazidas por um salvamento, mas falta o `projeto.json`, que é gravado por último. Também valida a cópia automática mais nova em `backups/` (ignorando cópias corrompidas, de outro projeto, iguais ao salvo ou recusadas em `backups/declined.txt`) e guarda a data de `projeto.json` (`savedLastWriteTimeOf()`).
  2. `replaceProject()` põe o projeto lido no lugar do aberto (na versão salva ou na cópia automática validada via `OpenVersion::NewerBackup`), na hora e sem esperar o disco. `startNewProject()` faz o mesmo com um projeto vazio, sem pasta. O que não foi salvo do anterior se perde, então quem chama pergunta antes.
  - A detecção de mídia faltando (`missingMedia()`) confere não só se o arquivo existe, mas também se abre para leitura, sem falhar a abertura do projeto.
  - A outra pasta fica em uso enquanto o projeto lido existir, mesmo que a pessoa ainda não tenha respondido. Desistir é só descartá-lo.
  - Uma gravação do projeto anterior que ainda esteja em andamento termina na pasta dele, que só fica livre depois disso.
  - Um backup mais novo que o `projeto.json` continua em `backups/`, e `newerBackup()` o informa.
  - Quando um projeto com algo não salvo sai (`replaceProject()`, `startNewProject()` ou, ao fechar, `declineCopies()`), os nomes das cópias desta sessão — as gravadas nela e, quando uma cópia foi aberta, ela e as mais antigas que ela — entram em `backups/declined.txt` (sempre podado aos arquivos que ainda existem em `backups/`), e essas cópias não são mais oferecidas. A cópia que a pessoa deixou de lado ao abrir a versão salva continua sendo oferecida até ela salvar. Salvar apaga essa marca.
- **Edições concorrentes:**
  - Editar enquanto uma criação, abertura ou recuperação de backup assíncrona está pendente faz o retorno falhar com `SessionChanged`, preservando o projeto editado (no caso de criar, a pasta já gravada no disco permanece intacta e a mensagem informa isso).
  - Editar durante "Salvar como" é permitido e mantém `hasUnsavedChanges() == true`.
  - Salvamentos em sequência continuam permitidos, e `savedRevision` / `lastAutosavedRevision` nunca diminuem dentro da mesma geração e pasta.
- **Reentrância em observadores:** trocar de projeto durante uma notificação (da sessão ou direto do `CommandBus::isNotifying()`) é recusado com `ReentrancyNotAllowed`. Retornos assíncronos que chegam durante uma notificação são adiados e entregues assim que a notificação mais externa termina, nunca descartados. Uma exceção em um retorno ou no próprio despachante não perde os outros retornos: se o despachante falhar, o retorno sai em `pumpCompletions()`. Vale também quando um observador edita o projeto (notificação dentro de notificação) ou roda um loop de mensagens.
- **Revisão contínua (#22):** ao criar, abrir, começar um projeto novo ou recuperar um backup, a revisão avança `+2` sobre a revisão atual da sessão (evitando redução ao reabrir o mesmo `projectId` e disparando releitura completa na interface), e observadores continuam recebendo eventos com o `projectId` correto e `projectReplaced = true` na troca.
- **Caminhos absolutos e robustez de codificação:** toda entrada de caminho da API é convertida para caminho absoluto imediatamente antes de enfileirar, impedindo desvio se o diretório de trabalho mudar. Nomes nativos inválidos em UTF-16/UTF-8 são ignorados sem exceção na busca de arquivos nossos e copiados pelo caminho nativo; toda tarefa da thread de E/S captura exceções e conclui com `IoError` sem encerrar o processo.
- **Links simbólicos, junções e OneDrive:**
  - A pasta do projeto em si pode estar atrás de uma junção ou link.
  - Dentro de `media/`, `stems/` e `backups/`, links simbólicos de pasta e junções NTFS (`IO_REPARSE_TAG_SYMLINK`, `IO_REPARSE_TAG_MOUNT_POINT`) são recusados com `PathEscapesProject` (evitando fuga para fora e recursão infinita em laços como `media/loop -> media`). Em `stems/`, "Salvar como" deixa para trás o item que tem um desses links e continua.
  - Links de arquivo cujo alvo canônico permanece dentro da pasta do projeto continuam aceitos.
  - Arquivos de nuvem como OneDrive (que também usam `FILE_ATTRIBUTE_REPARSE_POINT`, mas com tags `IO_REPARSE_TAG_CLOUD*` / `IO_REPARSE_TAG_ONEDRIVE`) são classificados pelo tipo real e **não** são recusados.
- **Rollback seguro em criar e "Salvar como":** diretórios são criados um nível por vez; cada arquivo e pasta efetivamente criado é registrado e, em caso de erro, desfeito em ordem inversa (pastas só são removidas se vazias, nunca com `remove_all`), preservando qualquer arquivo de terceiros criado concorrentemente. O mesmo vale se a operação for interrompida por uma exceção ou se a publicação do `projeto.json` não puder ser confirmada. Um arquivo ou uma pasta que outro programa criou no destino faz a operação falhar com `TargetNotEmpty` e não é tocado. O rollback confere a identidade de cada arquivo (volume, índice, tamanho e datas) e compara o conteúdo com o original antes de apagar: se alguém o trocou ou editou, ele fica, mesmo com as datas restauradas. Limite conhecido: no NTFS, só o conteúdo principal é comparado. Um fluxo alternativo acrescentado por outro programa, mesmo durante a comparação, muda a data de mudança e por isso protege o arquivo, a não ser que o programa também restaure essa data. Recusar qualquer fluxo extra deixaria sobras de toda música baixada da internet, que já vem com um (`Zone.Identifier`).
- **Origem ausente vs. mídia ausente:** se a pasta de origem sumir ou ficar inacessível antes de "Salvar como", a operação falha com `IoError`, a não ser que todas as músicas estejam nas pastas anteriores do projeto; mídias que já faltavam dentro de uma origem acessível continuam permitidas e informadas em `missingMedia()`.
- **Autosave e recuperação segura:**
  - Grava em `backups/autosave-AAAAMMDD-HHMMSS-mmm.json` a cada 2 minutos somente se houve alteração desde o último salvamento ou autosave, sem tocar em `projeto.json` nem marcar o projeto como salvo.
  - A retenção de 20 backups nunca apaga o autosave recém-gravado (mesmo se existirem backups com data futura após ajuste de relógio) e só marca a revisão como protegida após confirmar que o arquivo permanece em disco.
  - `openBackup()` exige que o arquivo seja regular, esteja diretamente em `backups/` do projeto aberto, siga o padrão de nome de autosave e tenha o mesmo `projectId` do projeto aberto; carrega como alteração não salva sem alterar `projeto.json`.
- **Encerramento seguro:** destruir `ProjectSession` (inclusive de dentro de um retorno assíncrono, com ou sem `dispatcher`) aguarda a gravação em andamento terminar, mantém a fila de retornos viva durante o dreno e nunca acessa objetos destruídos.
