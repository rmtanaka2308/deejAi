# Regras para agentes

Valem para qualquer agente (Claude, Codex, Antigravity) e para pessoas. O quê construir está em [docs/engenharia.md](docs/engenharia.md), que é a fonte da verdade. Se uma tarefa contradisser o documento, pare e avise; não escolha sozinho.

## Comandos

- Todas as checagens: `scripts/check.sh` (Git Bash no Windows). Só formatação e tipos: `scripts/check.sh --rapido`.
- Build e testes no Windows: `build.cmd debug` ou `build.cmd release`; com `abrir` no fim, abre o programa.
- Linux: `cmake --preset linux-debug`, `cmake --build --preset linux-debug`, `ctest --preset linux-debug`.

## Papéis

| Quem | Faz |
| --- | --- |
| Ricardo | Decide produto, visual, arquitetura, dependências e fim de fase |
| Claude | Planeja, divide tarefas, revisa e integra |
| Codex | C++ central: motor de áudio, modelo, comandos, MCP |
| Antigravity | React e TypeScript (interface e ponte de agentes), CI, testes de carga e C++ fora da thread de áudio: salvar, importar e exportar |
| Codex 6.3 | Design: telas, tokens e especificação de componentes |

Quem escreve o código não o revisa, porque quem revisa com contexto novo acha o que o autor não vê. Mudança comum tem um revisor: o Antigravity revisa o Codex, e Claude revisa o Antigravity. Mudança de alta prioridade tem dois: Claude e o agente, entre Codex e Antigravity, que não a escreveu. É de alta prioridade o que mexe na thread de áudio, nas correções do Tracktion, no modelo do projeto, em salvar e desfazer, ou em segurança e chaves. Se a cota do segundo revisor acabar, Claude revisa sozinho, integra, avisa Ricardo e marca o pull request com a etiqueta `segunda-revisao`. Quando o outro agente voltar, ele revisa o que está marcado, e a etiqueta só sai depois disso. A carga é dividida para não esgotar a assinatura de ninguém. No máximo duas tarefas em paralelo, sempre em áreas diferentes do código, para que uma não desfaça a outra.

Como revisar está em [REVIEW.md](REVIEW.md).

## Regras que não se quebram

1. **Thread de áudio:** nunca alocar ou liberar memória, travar mutex, fazer E/S, registrar log ou chamar o sistema (RNF-02), porque qualquer espera ali vira estalo no som. A comunicação com ela usa só estruturas sem lock. Ela nunca lê o modelo do projeto: recebe cópias imutáveis, e a memória antiga é liberada em outra thread. A única exceção são as travas internas do Tracktion ([ADR 0003](docs/adr/0003-tracktion-engine.md)).
2. **Barramento de comandos:** toda mudança no projeto passa por ele. Interface, IA e modo sala nunca mexem no modelo direto, senão o desfazer e a sincronização perdem mudanças.
3. **Edição é desfazível:** todo comando de edição valida os parâmetros, entra no desfazer e tem teste de aplicar, desfazer e refazer.
4. **Unidades:** posição na linha do tempo em batidas; posição dentro do arquivo em amostras; volume em dB; pan de -1 a 1. Assim a música continua certa quando o andamento muda.
5. **Ids:** sempre UUID, nunca índice, porque índices mudam quando algo é apagado ou reordenado.
6. **Dependências:** dependência nova precisa da aprovação de Ricardo, licença compatível com a AGPLv3, versão fixada e linha em [THIRD_PARTY.md](THIRD_PARTY.md).
7. **Segredos:** nenhum token, login ou chave no código, nos testes, nos logs ou no repositório. O repositório é público.
8. **Mídia de teste:** só áudio gerado por código ou com licença livre registrada. Nunca música comercial, pelo mesmo motivo.

Algumas regras também são checadas por máquina: a CI, a checagem `protegidos` e as regras de bloqueio em `.claude/settings.json`. As outras dependem de você e da revisão.

## Fluxo de uma tarefa

1. Cada tarefa é uma issue, com os códigos RF e RNF que cobre e os critérios de aceite.
2. Um branch por tarefa, saído da `main`: `feat/…`, `fix/…`, `docs/…` ou `chore/…`.
3. **Testes de aceite primeiro.** Antes de escrever o código, o autor escreve poucos testes que dizem quando a tarefa está pronta, de preferência de ponta a ponta ou de renderização. Mostra quais falham hoje e por quê, e para. Claude aprova os testes antes do código, porque é mais barato corrigir um mal-entendido nesse ponto. Depois de aprovados, eles só mudam com explicação no pull request. Tarefa só de documentação ou de configuração não precisa desse passo.
4. Mudança pequena, só o que a tarefa pede. Problema encontrado fora do escopo vira issue nova.
5. Antes de abrir ou atualizar o pull request, rode `scripts/check.sh`. Diga no pull request o que ele pulou.
6. Um pull request por tarefa, dizendo o que mudou, como foi testado e o que **não** foi verificado. O tamanho de referência é até 800 linhas alteradas, sem contar arquivo gerado. Tarefa que deve passar disso é dividida antes de começar, em partes que funcionam e são testadas sozinhas. Se não der para dividir, o pull request diz por quê.
7. Entra na `main` com CI verde, revisão de outro agente e comentários resolvidos. Mudança em uma área que Ricardo decide espera a aprovação dele. Mudança nos arquivos que definem as checagens (`.github/`, `.claude/`, `scripts/check.sh`, `AGENTS.md`, `CLAUDE.md`, `REVIEW.md`, testes de aceite) precisa da etiqueta `ricardo-aprovou`, que só Ricardo põe.

Nunca desligue, pule ou afrouxe um teste para a CI passar. Nunca diga que testou algo que não executou. Se algo de que você precisa estiver inacessível ou um teste parecer errado, envie o que tem e diga o que está bloqueando, em vez de contornar.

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
