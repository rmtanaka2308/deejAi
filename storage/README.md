# Persistência e sessão de projeto (`storage/`)

Este módulo implementa a criação, abertura, salvamento, salvamento como e autosave de projetos do deejAi (RF-01 e RNF-07), mantendo toda a E/S fora da thread de áudio (RNF-02) e da thread de mensagens.

## Estrutura da pasta do projeto

```text
MeuProjeto/
  projeto.json        estado completo do projeto em UTF-8 indentado
  media/              arquivos de áudio importados (relativos ao projeto)
  stems/              stems gerados
  cache/analise/      cache de análise (não copiado em "Salvar como")
  backups/            autosaves com data UTC (não copiados em "Salvar como")
```

## Formato do `projeto.json`

- **Codificação e layout:** UTF-8 sem BOM, indentado com 2 espaços, quebras de linha LF (`\n`) e chaves ordenadas de forma determinística (`std::map`). Reaproveita integralmente o leitor, o codificador e a validação de esquema de `contract/` (`Json`, `Snapshot`, `Validation` e `v1.schema.json`).
- **Limite de tamanho:** até **64 MiB** (`kMaxProjectFileBytes`), separado do limite de 1 MiB dos pedidos do contrato.
- **Precisão numérica:** inteiros fora do intervalo seguro de JSON (`[-(2^53 - 1), 2^53 - 1]`, ou `9007199254740991`) e números não finitos são recusados ao salvar com `UnrepresentableValue`, sem arredondamento silencioso.
- **Versões e campos desconhecidos:**
  - `formatVersion` é conferido antes da validação do esquema v1.
  - Versão maior que a conhecida (`formatVersion > 1`) falha com `UnsupportedFormatVersion` e não altera nada na pasta.
  - Versões antigas passam por uma cadeia de migração (`v -> v + 1`), preparada para crescer quando surgirem versões novas.
  - Qualquer campo desconhecido é recusado com `UnknownField`, evitando perda silenciosa de dados ao salvar de volta.
- **Reconstrução do motor:** `CommandBus::fromSnapshot` valida todas as regras do modelo (UUIDs únicos, referências de mídia e saída, ausência de ciclos entre barramentos, faixas de valores, parâmetros de efeito e trechos dentro da mídia) e remonta o `ValueTree` diretamente, com o desfazer vazio. Fades maiores que a duração do clipe (gerados por dividir, aparar ou mudar o BPM) são aceitos e preservados.

## Escrita segura e garantias de troca atômica

Cada gravação de `projeto.json` e de autosave segue cinco etapas (`AtomicFile.cpp`):

1. Cria um arquivo temporário exclusivo na **mesma pasta** do destino, com o padrão `.{alvo}.deejai-{32 hex}.tmp`.
2. Grava todos os bytes em laço, conferindo a contagem gravada.
3. Força a descida para o disco (`FlushFileBuffers` no Windows; `fsync` no POSIX) e confere o fechamento do descritor.
4. Confere o tamanho do temporário fechado em disco antes da troca.
5. Faz a troca atômica no mesmo volume:
   - **Windows:** usa `MoveFileExW(temp, destino, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)` em vez de `juce::File::replaceFileIn` e `ReplaceFileW`. Segundo a documentação da Microsoft, `ReplaceFileW` executa vários passos internos e pode falhar com `ERROR_UNABLE_TO_MOVE_REPLACEMENT` (1176) ou `ERROR_UNABLE_TO_MOVE_REPLACEMENT_2` (1177) depois de já ter movido o arquivo original, podendo deixar a pasta sem `projeto.json`. Já `MoveFileExW` na mesma pasta executa uma renomeação atômica de metadados no NTFS e desce a alteração para o disco antes de retornar. Em erros transitórios de bloqueio por antivírus ou sincronizadores (`ERROR_SHARING_VIOLATION`, `ERROR_ACCESS_DENIED`, `ERROR_LOCK_VIOLATION`, `ERROR_USER_MAPPED_FILE`), tenta novamente com recuo curto exponencial e, se persistir, remove o temporário e preserva o arquivo anterior intacto.
   - **Linux/POSIX:** usa `rename()` direto (sem o fallback de cópia não atômica presente em `juce::File::moveInternal`) seguido de `fsync()` no diretório pai para persistir a entrada do diretório.

Temporários abandonados por quedas só são limpos se seguirem exatamente o padrão `.{alvo}.deejai-{32 hex}.tmp` e forem arquivos regulares.

**Limites das garantias:** a persistência em queda de energia real depende também do sistema de arquivos e de o hardware/controlador de disco honrar o flush (caches voláteis que mentem sobre escrita em disco não podem ser compensados só em espaço de usuário).

## Sessão, "Salvar como", mídia ausente e autosave

- **`ProjectSession`:** dona do `CommandBus` e da pasta atual. Qualquer falha deixa a sessão e o projeto atual intactos. Ao criar, abrir ou recuperar um backup, a revisão continua a partir da contagem anterior (saltando `+2` para garantir releitura completa na interface mesmo quando o `projectId` se repete, conforme #22), e observadores continuam recebendo eventos com o `projectId` certo e `projectReplaced = true` na troca.
- **Criar e Salvar como:** só aceitam pasta inexistente ou vazia; recusam destino dentro da origem e caminhos relativos que escapam da pasta (`..` ou links simbólicos apontando para fora). "Salvar como" copia apenas `media/` e `stems/`, ignora `backups/` e `cache/`, mantém caminhos absolutos como estão e grava `projeto.json` por último; em caso de falha no meio, remove apenas o que esta operação criou.
- **Mídia ausente:** o projeto abre normalmente e informa a lista de mídias faltantes.
- **Autosave:** a cada 2 minutos (`kDefaultAutosaveInterval`), apenas quando há alterações desde o último salvamento ou autosave, grava `backups/autosave-AAAAMMDD-HHMMSS-mmm.json` com a mesma escrita atômica, sem tocar em `projeto.json` nem limpar o estado de alterações não salvas. Mantém os 20 arquivos mais recentes que seguem exatamente esse padrão de nome. Ao abrir, informa se existe backup mais novo que `projeto.json` sem recuperá-lo sozinho; `openBackup` permite abri-lo como alteração não salva.
- **Threads e encerramento:** o retrato (`ProjectSnapshot`) é copiado na thread de mensagens; gravações e cópias rodam em uma thread dedicada em fila FIFO, uma de cada vez. Editar durante uma gravação mantém `hasUnsavedChanges() == true`. Destruir a sessão aguarda a gravação em andamento terminar e descarta retornos atrasados com segurança.
- **Caminhos:** usa UTF-8 nas bordas e prefixo estendido `\\?\` / `\\?\UNC\` no Windows para suportar acentos, espaços, emojis e caminhos acima de 260 caracteres.
