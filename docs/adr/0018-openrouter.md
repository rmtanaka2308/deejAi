# 0018. OpenRouter com modelos gratuitos e ferramentas locais

- Estado: Proposta
- Data: 2026-12-29

## Contexto

O dono do projeto autorizou uma exceção à regra de usar apenas programas instalados com assinatura. O OpenRouter pode ser escolhido para o chat e o DJ automático com uma chave da própria pessoa e somente modelos gratuitos. Claude Code e Codex conservam a autenticação atual.

## Implementação proposta

A ponte usa o cliente HTTP do Node incluído no app. Lê `OPENROUTER_API_KEY` do ambiente e confere a chave em `/api/v1/key`. A chave fica fora dos comandos, preferências, arquivos de projeto e processos dos outros agentes iniciados pela ponte. As chamadas ao serviço recusam redirecionamentos. Erros viram mensagens locais, sem copiar o corpo da resposta. A configuração está no [guia do usuário](../../README.md#usar-os-modelos-gratuitos-do-openrouter).

O padrão é [openrouter/free](https://openrouter.ai/docs/guides/routing/routers/free-router). O catálogo oferece também identificadores explícitos terminados em `:free` com ferramentas e preços zerados. A ponte recusa modificadores extras e limita o [preço por pedido e por token](https://openrouter.ai/docs/guides/routing/provider-selection) a zero. Se um modelo específico ficar indisponível, a ponte tenta o roteador gratuito uma vez naquele pedido, preservando os resultados das ferramentas já executadas. O esgotamento da cota gratuita é informado no chat.

O serviço e seus provedores recebem instruções, conversa, descrições de ferramentas e resultados de texto que podem identificar músicas e o projeto. A ponte não envia o áudio nem as credenciais do servidor MCP. Apenas as ferramentas anunciadas pelo servidor local podem ser chamadas. Continuam valendo as permissões do modo atual, o rascunho do pedido e o barramento de comandos.

O histórico em memória conserva até 20 trocas concluídas por conversa. Cada pedido permite até 16 consultas ao modelo e 48 chamadas de ferramentas, com cancelamento tanto da consulta quanto da ferramenta em andamento. O limite de ferramentas é uma proteção contra repetição. Os limites próprios da Sala continuam valendo.

## Consequências

A disponibilidade dos modelos, a política de dados e a cota dependem do serviço. O modelo que responde pode variar entre consultas. O texto final chega de uma vez, com as chamadas de ferramentas mostradas durante o preparo. A seleção e a execução musical local continuam disponíveis sem o serviço.
