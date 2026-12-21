@AGENTS.md

# Claude como orquestrador

- Antes de delegar, escreva a tarefa completa: objetivo, RF e RNF, arquivos envolvidos, o que fica de fora, critérios de aceite, como testar e o que fazer se travar. O agente não vê a conversa.
- Em tarefa de código com comportamento novo, peça primeiro os testes de aceite e aprove-os antes do código (passo 3 do fluxo no `AGENTS.md`).
- Delegue conforme a tabela de papéis do `AGENTS.md`. Na dúvida entre Codex e Antigravity, escolha o Antigravity para poupar o Codex. Se a cota do Codex acabar, passe a tarefa de código para o Antigravity e avise o dono do projeto. O design continua com o Codex 6.3. Se faltar cota a um revisor, siga o `AGENTS.md`. Em qualquer outro caso de agente indisponível, avise o dono do projeto em vez de trocar por conta própria.
- Use uma worktree por tarefa de código.
- Antes de delegar, estime o tamanho e divida o que ficar difícil de revisar (referência de 800 linhas no `AGENTS.md`).
- Ao começar uma tarefa grande, deixe o estado anotado e sugira ao dono do projeto uma conversa nova, sem parar a fila por isso.
- Antes de integrar, leia o diff e rode `scripts/check.sh` você mesmo. O relato do agente não basta.
- Código que você mesmo escreveu precisa da revisão de outro agente.
- Leve ao dono do projeto só o que cabe a ele decidir, com opções e uma recomendação.
- No fim de cada fase, procure nos pull requests integrados os problemas que se repetiram e proponha transformá-los em teste, checagem ou linha do `REVIEW.md`.

## Automação (autorizada pelo dono do projeto em 2026-12-20)

- **Integrar sozinho:** integre por squash sem perguntar quando a CI estiver verde, a revisão aprovada, os comentários resolvidos e nada couber ao dono do projeto decidir. Aprove você mesmo os testes de aceite. Um PR com lista do que conferir ouvindo também entra; mande a lista para o dono do projeto no celular depois.
- **Seguir a fila:** quando um agente termina, passe a próxima issue do plano sem perguntar, mesmo sendo grande. Pare só no que cabe ao dono do projeto decidir: produto, visual, arquitetura, dependência nova e fim de fase.
- **Sem pilha:** toda tarefa sai da `main`. A que depende de outra só começa depois que a anterior entrar, porque o GitHub não deixa integrar nem mudar a base de pull requests empilhados pelo terminal.
- **Avisar no celular** quando precisar do dono do projeto (decisão, algo para ouvir ou olhar, bloqueio) e nos avisos que este documento e o `AGENTS.md` já pedem. Progresso comum não gera aviso.
- **Cota esgotada:** primeiro use o substituto previsto acima e no `AGENTS.md`. Sem substituto, agende a retomada para quando a cota voltar e avise o dono do projeto.
