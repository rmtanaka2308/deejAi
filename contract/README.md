# Contrato de comandos v1

O arquivo `v1.schema.json` usa JSON Schema 2020-12. A raiz descreve um pedido. Em `$defs` ficam também `Response`, `ChangeEvent` e `ProjectSnapshot`. O CMake embute o esquema no motor.

Na thread de mensagens, `handleRequest` recebe o barramento da sessão e texto JSON em UTF-8. O WebView chama `projectRequest` e escuta `projectChanged`. Cada pedido admite até 1 MiB e profundidade 32, com a raiz no nível zero. Chaves repetidas, caracteres NUL e amostras fora do intervalo inteiro seguro do JavaScript são recusados.

```json
{"op":"execute","command":{"kind":"set_volume","targetId":"master","volumeDb":-3}}
```

Use `executeGroup` para um grupo atômico e `beginTransaction` e `commitTransaction` para reunir os passos de um arraste. O barramento valida as regras de negócio e controla o histórico. A interface lê o retrato com `readProject` e relê quando detecta um salto nas revisões. O caminho de um erro aponta para o campo ou, quando o motor não o identifica, para o comando, o grupo ou a operação.

## Como acrescentar um comando

1. Acrescente o comando tipado ao motor e defina o objeto em `$defs`, com `kind.const` igual a `commandName()`. Liste os campos obrigatórios, feche o objeto com `additionalProperties: false` e inclua a referência em `Command.oneOf`.
2. Faça a conversão em `CommandBridge.cpp` e acrescente um caso com valores distintos em `ContractTests.cpp`. Se usar uma palavra-chave nova, implemente-a em `Validation.cpp` e `generate.mjs` com testes.
3. Na raiz, rode `node contract/generate.mjs` e versione `ui/contract.generated.ts`. Para conferir sem alterar arquivos, rode `node contract/generate.mjs --check`. A CI e o CTest fazem essa conferência.
4. Se houver um código de erro novo, atualize o esquema, o mapeamento C++ e a mensagem em `ui/commands.ts`. Rode `build.cmd debug` e `build.cmd release`.
