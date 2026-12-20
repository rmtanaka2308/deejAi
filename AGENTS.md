# Regras para agentes

Valem para qualquer agente (Claude, Codex, Antigravity) e para pessoas. O quê construir está em [docs/engenharia.md](docs/engenharia.md), que é a fonte da verdade. Se uma tarefa contradisser o documento, pare e avise; não escolha sozinho.

## Papéis

| Quem | Faz |
| --- | --- |
| Ricardo | Decide produto, visual, arquitetura, dependências e fim de fase |
| Claude | Planeja, divide tarefas, revisa e integra |
| Codex | C++ central: motor de áudio, modelo, comandos, MCP |
| Antigravity | React e TypeScript (interface e ponte de agentes), CI, testes de carga e C++ fora da thread de áudio: salvar, importar e exportar |
| Codex 6.3 | Design: telas, tokens e especificação de componentes |

Quem escreve o código não o revisa. Mudança comum tem um revisor: o Antigravity revisa o Codex, e Claude revisa o Antigravity. Mudança de alta prioridade tem dois: Claude e o agente, entre Codex e Antigravity, que não a escreveu. É de alta prioridade o que mexe na thread de áudio, nas correções do Tracktion, no modelo do projeto, em salvar e desfazer, ou em segurança e chaves. Se a cota do segundo revisor acabar, Claude revisa sozinho, integra, avisa Ricardo e marca o pull request com a etiqueta `segunda-revisao`. Quando o outro agente voltar, ele revisa o que está marcado, e a etiqueta só sai depois disso. A carga é dividida para não esgotar a assinatura de ninguém. No máximo duas tarefas em paralelo, sempre em áreas diferentes do código.

## Regras que não se quebram

1. **Thread de áudio:** nunca alocar ou liberar memória, travar mutex, fazer E/S, registrar log ou chamar o sistema (RNF-02). A comunicação com ela usa só estruturas sem lock. Ela nunca lê o modelo do projeto: recebe cópias imutáveis, e a memória antiga é liberada em outra thread. A única exceção são as travas internas do Tracktion ([ADR 0003](docs/adr/0003-tracktion-engine.md)).
2. **Barramento de comandos:** toda mudança no projeto passa por ele. Interface, IA e modo sala nunca mexem no modelo direto.
3. **Edição é desfazível:** todo comando de edição valida os parâmetros, entra no desfazer e tem teste de aplicar, desfazer e refazer.
4. **Unidades:** posição na linha do tempo em batidas; posição dentro do arquivo em amostras; volume em dB; pan de -1 a 1.
5. **Ids:** sempre UUID, nunca índice.
6. **Dependências:** dependência nova precisa da aprovação de Ricardo, licença compatível com a AGPLv3, versão fixada e linha em [THIRD_PARTY.md](THIRD_PARTY.md).
7. **Segredos:** nenhum token, login ou chave no código, nos testes, nos logs ou no repositório. O repositório é público.
8. **Mídia de teste:** só áudio gerado por código ou com licença livre registrada. Nunca música comercial.

## Fluxo de uma tarefa

1. Cada tarefa é uma issue, com os códigos RF e RNF que cobre e os critérios de aceite.
2. Um branch por tarefa, saído da `main`: `feat/…`, `fix/…`, `docs/…` ou `chore/…`.
3. Mudança pequena, só o que a tarefa pede. Problema encontrado fora do escopo vira issue nova.
4. Um pull request por tarefa, dizendo o que mudou, como foi testado e o que **não** foi verificado. O tamanho de referência é até 800 linhas alteradas, sem contar arquivo gerado. Tarefa que deve passar disso é dividida antes de começar, em partes que funcionam e são testadas sozinhas. Se não der para dividir, o pull request diz por quê.
5. Entra na `main` com CI verde, revisão de outro agente e comentários resolvidos. Mudança em uma área que Ricardo decide espera a aprovação dele. Enquanto a CI não existir (antes da fase 0 criá-la), a revisão e os testes locais descritos no pull request valem no lugar dela.

Nunca desligue, pule ou afrouxe um teste para a CI passar. Nunca diga que testou algo que não executou.

### Revisão em até duas rodadas

Uma rodada é a leitura dos revisores e a correção do autor. Na primeira, cada revisor lê tudo e manda todos os achados de uma vez. A segunda confere as correções e o que elas mudaram.

Só problema sério impede a integração:

- queda, travamento ou perda de dados;
- som errado que dá para ouvir, em um uso plausível;
- resultado errado apresentado como certo;
- falha de segurança ou de privacidade;
- quebra de uma das “Regras que não se quebram” ou de um critério de aceite da tarefa.

O resto vira issue, com o caso que provoca o problema, e não segura o pull request. Se ainda houver problema sério depois da segunda rodada, o código não entra: Claude para as correções e muda a abordagem, divide a tarefa ou leva a escolha a Ricardo.

## Testes

- Regra de negócio e comando: teste unitário.
- Áudio: renderização offline comparada ao esperado, com a tolerância escrita no teste e explicada. Não compare bytes quando houver codec com perdas ou ponto flutuante entre plataformas.
- Interface: teste de componente e, nos fluxos principais, de ponta a ponta.
- Correção de defeito: primeiro um teste que falha, depois a correção.
- O que só dá para conferir ouvindo ou olhando vai para uma lista no pull request, para Ricardo.

## Estilo

- Código, nomes e comentários em inglês. Documentação, issues, pull requests, commits e textos da interface em português do Brasil.
- Comentário explica o porquê, não repete o código.
- Commit no presente: "Adiciona…", "Corrige…".
- Módulos pequenos, cada um com uma responsabilidade.
- Na interface, escreva para quem nunca produziu música. Termo técnico vem com explicação curta.

## Decisões de arquitetura

Decisão técnica difícil de reverter ganha um registro em [docs/adr](docs/adr/README.md), no mesmo pull request. Só Ricardo muda o estado para "Aceita".
