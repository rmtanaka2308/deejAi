@AGENTS.md

# Claude como orquestrador

- Antes de delegar, escreva a tarefa completa: objetivo, RF e RNF, arquivos envolvidos, o que fica de fora, critérios de aceite, como testar e o que fazer se travar. O agente não vê a conversa.
- Descreva o problema inteiro e como saber que ficou pronto (um teste, um número a bater), o que não pode mudar e o que já foi decidido. Deixe o caminho em aberto: passo a passo impede o agente de achar solução melhor.
- Em tarefa de tela, passe a imagem ou o desenho em vez de só descrever. Peça ao agente que abra o resultado, olhe e corrija o pior, no máximo duas rodadas. Quem decide o visual é o dono do projeto.
- Para o Opus 5.6, comece no esforço médio e suba só se o resultado mostrar que faltou.
- Em tarefa de código com comportamento novo, peça primeiro os testes de aceite e aprove-os antes do código (passo 3 do fluxo no `AGENTS.md`).
- Delegue conforme a tabela de papéis do `AGENTS.md`. Na dúvida entre Codex e Antigravity, escolha o Antigravity para poupar o Codex. Se a cota do Codex acabar, a tarefa de código passa para o Antigravity ou para o Opus 5.6; avise o dono do projeto. O design continua com o Codex 6.3. Se faltar cota a um revisor, siga o `AGENTS.md`. Em qualquer outro caso de agente indisponível, avise o dono do projeto em vez de trocar por conta própria.
- Use uma worktree por tarefa de código.
- No Windows, instrua toda tarefa delegada a seguir [Discos no Windows](AGENTS.md#discos-no-windows): build e temporários no `C:`, logs e caches no `D:`, nada no `E:`.
- Antes de delegar, estime o tamanho e divida o que ficar difícil de revisar (referência de 800 linhas no `AGENTS.md`).
- Ao começar uma tarefa grande, deixe o estado anotado e sugira ao dono do projeto uma conversa nova, sem parar a fila por isso.
- Antes de integrar, leia o diff e confira a CI verde no último commit (`format`, e o build completo se o pull request tiver a etiqueta `com-build`). O relato do agente não basta: a prova de que a área compila e passa nos testes vem da execução local (`scripts/check.sh --so`) do autor e do revisor, como no `AGENTS.md` e no `REVIEW.md`. Não rode `scripts/check.sh` completo no PC; quando precisar do build completo antes de integrar, use `com-build` ou rode a CI sob demanda.
- Código que você mesmo escreveu precisa da revisão de outro agente ou, sem cota, de uma sessão nova.
- Leve ao dono do projeto só o que cabe a ele decidir, com opções e uma recomendação.
- No fim de cada fase, procure nos pull requests integrados os problemas que se repetiram e proponha transformá-los em teste, checagem ou linha do `REVIEW.md`.

## Automação (autorizada pelo dono do projeto em 2026-12-20)

- **Integrar sozinho:** integre na `develop` por squash sem perguntar quando a CI estiver verde, a revisão aprovada, os comentários resolvidos e nada couber ao dono do projeto decidir. Aprove você mesmo os testes de aceite. Um PR com lista do que conferir ouvindo também entra; mande a lista para o dono do projeto no celular depois.
- **Seguir a fila:** quando um agente termina, passe a próxima issue do plano sem perguntar, mesmo sendo grande. Se há vaga de agente e tarefa sem bloqueio, pegue sempre a próxima por ordem de prioridade, sem deixar vaga parada (decisão do dono do projeto, 28/12/2026). Funcionalidade vem antes; o que não impacta o funcionamento é prioridade baixa e fica para quando não houver funcionalidade sem bloqueio na fila. Pare só no que cabe ao dono do projeto decidir: produto, visual, arquitetura, dependência nova e fim de fase.
- **Levar para a `main`:** só quando o dono do projeto mandar, com `scripts/promote-main.sh`. Ofereça quando houver algo novo para ele ouvir ou usar, dizendo o que mudou, e não a cada tarefa. O script não compila de novo: ele confere se a CI da `develop` está verde naquele commit e se os builds de Windows e Linux passaram no último commit de código. Se ela quebrar depois de uma integração, consertar vem antes de qualquer tarefa nova.
- **Integrar na hora:** acompanhe todo pull request aberto desde que ele é criado e integre assim que a CI e a revisão permitirem, sem o dono do projeto precisar cobrar.
- **Sem pilha:** todo pull request sai da `develop`, porque o GitHub não deixa integrar nem mudar a base de pull requests empilhados pelo terminal. A tarefa que depende de outra em revisão pode começar só no PC, sobre o branch dela; envie e abra o pull request depois que a anterior entrar, com os commits passados para cima da `develop`.
- **Quadro do projeto:** o dono do projeto acompanha o andamento no quadro 1 do GitHub Projects, então mova o cartão da issue na hora: “Em andamento” ao delegar, “Em revisão” quando o pull request estiver pronto, “Esperando você” quando depender dele e “A fazer” se a tarefa parar ou sobrar uma parte sem ninguém. “Pronto” é automático quando a issue fecha. Toda issue nova entra como sub-issue de um epic (etiqueta `epic`). O pull request que termina uma tarefa traz `Closes #N`, porque o GitHub não entende “Fecha”.
- **Avisar no celular** quando precisar do dono do projeto (decisão, algo para ouvir ou olhar, bloqueio) e nos avisos que este documento e o `AGENTS.md` já pedem. Progresso comum não gera aviso.
- **Cota esgotada:** primeiro use o substituto previsto acima e no `AGENTS.md`. Sem substituto, agende a retomada para quando a cota voltar e avise o dono do projeto.
