# 0006. Operações longas como trabalhos com progresso

- Estado: Aceita
- Data: 2026-12-19

## Contexto
A RNF-05 diz que importar, exportar, analisar e separar stems confirmam o início em menos de 100 ms e avisam progresso e conclusão depois. O contrato de comandos só cobre edição, desfazer e leitura do projeto, então não há formato para isso.

A sessão de projeto da F1-3 resolveu o próprio caso com funções de retorno e códigos de erro dela. Sem um padrão, a importação (F1-4) e a exportação (F1-9) criariam outros dois, e a interface e o servidor MCP teriam de aprender todos.

## Decisão
1. Uma operação longa é um **trabalho**, com `id` UUID e um tipo. O pedido valida os parâmetros e responde na hora com o `id`, ou com um erro, sem ter começado nada.
2. Os estados são `queued`, `running`, `done`, `failed` e `cancelled`. Todo trabalho termina em exatamente um dos três últimos.
3. Um evento único, `jobChanged`, leva `id`, tipo, estado, progresso de 0 a 1 (ausente quando não dá para estimar) e o resultado ou o erro. Uma leitura lista os trabalhos ativos e os terminados há pouco, para a página que recarregou e para a IA consultar.
4. Cancelar é um pedido. O trabalho para assim que puder e remove só o que ele criou. Depois do ponto sem volta, o pedido não interrompe nada: o trabalho segue e termina com o resultado real, `done` ou `failed`. As operações de sessão (regra 8) não aceitam cancelamento.
5. O trabalho roda fora da thread de mensagens e nunca na thread de áudio. Ele recebe um retrato imutável e não mexe no modelo.
6. Quando o resultado edita o projeto aberto, a mudança entra por um comando do barramento, na thread de mensagens, como um passo de desfazer. Se o projeto foi trocado nesse meio-tempo, o resultado é descartado e o trabalho termina em `failed`. Em um pedido da IA, o comando vai para o rascunho dela ([ADR 0005](0005-pedido-da-ia-em-rascunho.md)), e o resultado é descartado se o rascunho já não existir. Criar, abrir e recuperar não são edições: trocam o projeto inteiro, na thread de mensagens, e começam com o desfazer vazio. Se a pessoa editar enquanto uma delas roda, a troca não acontece e o trabalho termina em `failed`, com `SessionChanged`.
7. Os erros usam o formato do contrato: código, caminho e mensagem. Os códigos de armazenamento e de mídia entram na mesma lista do esquema, para a interface ser obrigada a ter um texto para cada um.
8. Criar, abrir, recuperar e "salvar como" são exclusivos: com um deles em andamento, outra operação de sessão é recusada na hora.

Tocar, pausar, parar e ajustar o loop respondem na hora e não são trabalhos.

## Alternativas
- **Cada módulo com o próprio retorno:** é o caminho atual e multiplica formatos.
- **Responder só no fim:** descumpre a RNF-05 e deixa a interface sem progresso nem cancelamento.
- **Só consultar, sem evento:** serve para a IA, mas a interface ficaria perguntando o tempo todo.

## Consequências
- Importação, exportação, análise, stems e a preparação de áudio para mudar o BPM usam o mesmo mecanismo.
- A sessão da F1-3 não precisa ser reescrita: uma camada fina a liga aos trabalhos quando a interface for conectada (F1-10).
- O contrato ganha pedidos, um evento e códigos de erro novos, conferidos pelos mesmos testes dos comandos.
- O mecanismo precisa existir antes da F1-4.
- Arquivos copiados por uma importação cujo rascunho foi descartado sobram em `media/`. A limpeza deles precisa de uma regra própria.
