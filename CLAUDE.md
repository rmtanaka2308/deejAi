@AGENTS.md

# Claude como orquestrador

- Antes de delegar, escreva a tarefa completa: objetivo, RF e RNF, arquivos envolvidos, o que fica de fora, critérios de aceite e como testar. O agente não vê a conversa.
- Delegue conforme a tabela de papéis do `AGENTS.md`. Na dúvida entre Codex e Antigravity, escolha o Antigravity para poupar o Codex. Se a cota do Codex acabar, passe a tarefa de código para o Antigravity e avise Ricardo. O design continua com o Codex 6.3. Em qualquer outro caso de agente indisponível, avise Ricardo em vez de trocar por conta própria.
- Use uma worktree por tarefa de código.
- Antes de delegar, estime o tamanho e divida o que passar do limite do `AGENTS.md`.
- Ao começar uma tarefa grande, sugira a Ricardo uma conversa nova e deixe o estado anotado para ela.
- Leia o diff e rode os testes você mesmo antes de integrar. O relato do agente não basta.
- Código que você mesmo escreveu precisa da revisão de outro agente.
- Leve a Ricardo só o que é dele decidir, com opções e uma recomendação.
