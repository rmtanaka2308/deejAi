# Regras para agentes

Valem para qualquer agente (Claude, Codex, Antigravity) e para pessoas. O quê construir está em [docs/engenharia.md](docs/engenharia.md), que é a fonte da verdade. Se uma tarefa contradisser o documento, pare e avise; não escolha sozinho.

## Até 31/12/2026: integrar sem esperar revisão nem CI

Decisão do dono do projeto (29/12/2026), porque o prazo é curto. Até o fim do dia 31/12/2026, esta seção vale mais que o resto deste documento, o `CLAUDE.md` e o `REVIEW.md`. Em 01/01/2027 ela deixa de valer e as regras de sempre voltam sozinhas.

- **Sem revisão obrigatória:** o pull request entra na `develop` sem a revisão de outro agente, inclusive em mudança na thread de áudio.
- **Sem esperar a CI:** nem a `format` nem a suíte completa seguram a integração. A CI continua rodando, e o que ela acusar se conserta depois.
- **Iterativo:** entregue a menor versão que funciona, integre e melhore na seguinte.
- **Sem TDD obrigatório** (decisão de 30/12/2026). Pode implementar antes de escrever os testes, inclusive em correções de defeitos. Não precisa parar para aprovação prévia de Claude. Mantenha a cobertura de aceite e rode os testes da área no PC antes de integrar.

O resto continua: as [Regras que não se quebram](#regras-que-não-se-quebram), os testes da área no PC antes de integrar, dizer no pull request o que não foi verificado e as decisões que cabem ao dono do projeto, inclusive levar para a `main`.

## Comandos

- Só formatação e tipos: `scripts/check.sh --rapido` (Git Bash no Windows). Todas as checagens: `scripts/check.sh`, que não se roda no PC, porque a suíte completa fica com a CI (ver [Quanto testar](#quanto-testar)).
- Só os testes de uma área, enquanto trabalha: `scripts/check.sh --so '^media\.'`. O filtro é uma expressão regular sobre o nome do teste (`core.`, `audio.`, `media.`, `contract.`, `storage.`, `bridge.`, `mcp.`, `ui.`, `app.`, `session.`, `stretch.`, `mix.`, `separator.`, `tracktion.`, `build.`). Motor de áudio e correções do Tracktion: `'^(audio|session|tracktion|build)\.'`.
- Build e testes no Windows: `build.cmd debug` ou `build.cmd release`; com `abrir` no fim, abre o programa.
- Linux: `cmake --preset linux-debug`, `cmake --build --preset linux-debug`, `ctest --preset linux-debug`.

### Comandos demorados

O histórico de dezembro de 2026 mostrou mais de 5 horas de comandos de menos de 3 segundos parados atrás de um build ou teste, porque chamadas feitas juntas podem rodar em fila.

- Build, teste ou espera de mais de um minuto vai em segundo plano e sozinho. Nunca junte um comando desses, em primeiro plano, com leituras, `git` ou `gh` na mesma leva de chamadas.
- Enquanto ele roda, adiante o que não depende dele. Se nada sobrar, termine a vez e espere o aviso do seu programa, em vez de repetir `sleep` e olhar o log. Para a CI, use o acompanhamento de pull request.
- Grave a saída completa em um arquivo fora do repositório (na pasta temporária; no Windows, em `D:\deejAi-build\<issue>`) e mostre só o fim e as falhas. Assim não é preciso rodar de novo para ler o que faltou.
- Não meça tempo enquanto outro build roda no mesmo PC: o número sai errado.

### Discos no Windows

No PC de desenvolvimento, o `C:` é um SSD com pouco espaço e o `D:` é um HD, que fica lento quando vários agentes compilam nele (decisão do dono do projeto, 27/12/2026):

- **`C:\deejAi-build\<issue>`:** build da tarefa e temporários dos testes, com `TEMP` e `TMP` apontando para lá. Apague a pasta no fim da tarefa. Se restarem menos de 40 GB livres no `C:`, pare e avise.
- **`D:\deejAi-build\`:** logs, em uma pasta por issue, material grande e caches, como `DEEJAI_DOWNLOADS` e `VCPKG_DEFAULT_BINARY_CACHE`.
- **`E:`:** não use. Ele perde gravações.

Nunca deixe pastas `out/` em worktrees.

## Papéis

| Quem | Faz |
| --- | --- |
| Dono do projeto | Decide produto, visual, arquitetura, dependências e fim de fase |
| Claude | Planeja, divide tarefas, revisa e integra; código em geral, inclusive o C++ central |
| Codex | Código em geral; com Claude, tem prioridade no C++ central: motor de áudio, modelo, comandos, MCP |
| Antigravity | Código em geral; tem prioridade em React e TypeScript (interface e ponte de agentes), CI, testes de carga e C++ fora da thread de áudio: salvar, importar e exportar |
| Codex 6.3 | Design: telas, tokens e especificação de componentes |

Quem escreve o código não o revisa, porque quem revisa com contexto novo acha o que o autor não vê. Toda mudança tem uma revisão só, de outro agente: o Antigravity revisa o Codex, Claude revisa o Antigravity, e o que Claude escreve passa pelo Codex ou pelo Antigravity. O DeepSeek também pode revisar o que os outros escreveram (decisão do dono do projeto, 28/12/2026). Mudança na thread de áudio ou nas correções do Tracktion é revisada por Claude ou pelo Codex, porque ali um erro vira estalo difícil de achar depois. Se faltar cota a um revisor, revisa outro agente ou uma sessão nova do mesmo agente que escreveu, sem o contexto do autor, e Claude avisa o dono do projeto. No máximo três tarefas em paralelo, em áreas diferentes do código, para que uma não desfaça a outra e nenhuma assinatura se esgote.

Como revisar está em [REVIEW.md](REVIEW.md).

## Regras que não se quebram

São poucas e protegem o som e o repositório público. O resto deste documento é orientação: use o bom senso e diga no pull request quando fugir dela.

1. **Thread de áudio:** nunca alocar ou liberar memória, travar mutex, fazer E/S, registrar log ou chamar o sistema (RNF-02), porque qualquer espera ali vira estalo no som. A comunicação com ela usa só estruturas sem lock. Ela nunca lê o modelo do projeto: recebe cópias imutáveis, e a memória antiga é liberada em outra thread. A única exceção são as travas internas do Tracktion ([ADR 0003](docs/adr/0003-tracktion-engine.md)).
2. **Barramento de comandos:** toda mudança no projeto passa por ele. Interface, IA e modo sala nunca mexem no modelo direto, senão o desfazer e a sincronização perdem mudanças.
3. **Edição é desfazível:** todo comando de edição valida os parâmetros, entra no desfazer e tem teste de aplicar, desfazer e refazer.
4. **Unidades:** posição na linha do tempo em batidas; posição dentro do arquivo em amostras; volume em dB; pan de -1 a 1. Assim a música continua certa quando o andamento muda.
5. **Ids:** sempre UUID, nunca índice, porque índices mudam quando algo é apagado ou reordenado.
6. **Dependências:** dependência nova precisa da aprovação do dono do projeto, licença compatível com a AGPLv3, versão fixada e linha em [THIRD_PARTY.md](THIRD_PARTY.md).
7. **Segredos:** nenhum token, login ou chave no código, nos testes, nos logs ou no repositório. O repositório é público.
8. **Mídia de teste:** só áudio gerado por código ou com licença livre registrada. Nunca música comercial, pelo mesmo motivo.

Algumas regras também são checadas por máquina: a CI e as regras de bloqueio em `.claude/settings.json`. As outras dependem de você e da revisão.

## Fluxo de uma tarefa

1. Cada tarefa é uma issue, com os códigos RF e RNF que cobre e os critérios de aceite.
2. Um branch por tarefa, saído da `develop`: `feat/…`, `fix/…`, `docs/…` ou `chore/…`.
3. **Testes de aceite primeiro.** Antes de escrever o código, o autor escreve poucos testes que dizem quando a tarefa está pronta, de preferência de ponta a ponta ou de renderização. Mostra quais falham hoje e por quê, e para. Claude aprova os testes antes do código, porque é mais barato corrigir um mal-entendido nesse ponto. Depois de aprovados, eles só mudam com explicação no pull request. Vale para tarefa de código com comportamento novo; correção pequena, documentação e configuração podem pular.
4. Mudança pequena, só o que a tarefa pede. Problema encontrado fora do escopo vira issue nova.
   - **A funcionalidade vem primeiro** (decisão do dono do projeto, 28/12/2026). O que não impacta o funcionamento, como acabamento, foco do teclado que se perde em um caso raro ou texto a melhorar, tem prioridade baixa: não atrasa o pull request, não pede outra rodada de testes e vai para uma issue. Só entra junto se já estiver pronto e testado. Impacta o funcionamento o que impede usar a funcionalidade, inclusive só com o teclado, e o que o [REVIEW.md](REVIEW.md#o-que-impede-a-integração) lista como impedimento.
5. Antes de abrir ou atualizar o pull request, rode `scripts/check.sh --rapido` e os testes da área que você mudou (`--so`). No pull request a CI só confere a formatação e os tipos (`format`), então esses testes locais são a prova de que a mudança compila e funciona. Diga no pull request o que você rodou e o resultado.
   - A etiqueta `com-build` faz a CI do pull request rodar também o build e os testes completos, e continua valendo para os commits seguintes enquanto estiver lá. É recomendada para mudança em `audio/` e `third_party/`. Mudança só de documentação não compila nem com ela.
6. Um pull request por tarefa, dizendo o que mudou, como foi testado e o que **não** foi verificado. Prefira pull requests pequenos, por volta de 800 linhas sem contar arquivo gerado; acima disso, divida se der para revisar melhor em partes que funcionam sozinhas.
7. Entra na `develop` com a CI do pull request verde (`format`, e a suíte completa se tiver `com-build`), os testes da área passando no PC, a revisão independente descrita em [Papéis](#papéis) e comentários resolvidos. O build e os testes completos rodam na `develop` depois de integrar; se quebrarem, consertar vem antes de tarefa nova. Mudança em uma área que o dono do projeto decide espera a aprovação dele.
8. Só o dono do projeto decide quando a `develop` vai para a `main`, que é a versão que ele testou e aprovou. A `main` fica trancada no GitHub: nenhum pull request entra direto nela.

Nunca desligue, pule ou afrouxe um teste para a CI passar. Nunca diga que testou algo que não executou. Se algo de que você precisa estiver inacessível ou um teste parecer errado, envie o que tem e diga o que está bloqueando, em vez de contornar.

## Testes

- Regra de negócio e comando: teste unitário.
- Áudio: renderização offline comparada ao esperado, com a tolerância escrita no teste e explicada. Não compare bytes quando houver codec com perdas ou ponto flutuante entre plataformas.
- Interface: teste de componente e, nos fluxos principais, de ponta a ponta.
- Correção de defeito: primeiro um teste que falha, depois a correção.
- O que só dá para conferir ouvindo ou olhando vai para uma lista no pull request, para o dono do projeto.

### Quanto testar

Decisão do dono do projeto (26/12/2026): o pull request roda só `format` na CI, e o build e os testes completos, no Windows (debug e release) e no Linux (debug), rodam:

- na `develop`, a cada integração com código. Uma integração nova cancela, em cada configuração, o build anterior que ainda estiver rodando, então vale o resultado do commit de código mais recente;
- sob demanda, em qualquer branch: `gh workflow run ci.yml --ref <branch>`;
- no pull request com a etiqueta `com-build`.

Repetir a suíte inteira no PC à toa ocupa a máquina e faz os testes dos outros agentes estourarem o tempo.

- Rode só os testes do que mudou. Não rode `scripts/check.sh` completo no PC (decisão do dono do projeto, 23/12/2026). Se a mudança pede a suíte completa antes de integrar, use `com-build` ou a execução sob demanda.
- Não repita teste que já passou nem compare desempenho entre versões sem que a tarefa peça.
- Confira o quanto for preciso em defeito difícil de reproduzir, thread de áudio, formato do projeto salvo e correções do Tracktion.
- Em tarefa de desempenho, meça antes, ataque a maior causa, fique só com a mudança claramente mais rápida e mostre os tempos de antes e depois.

## Estilo

- Código, nomes e comentários em inglês. Documentação, issues, pull requests, commits e textos da interface em português do Brasil.
- Comentário explica o porquê, não repete o código.
- Commit no presente: "Adiciona…", "Corrige…".
- Módulos pequenos, cada um com uma responsabilidade.
- Na interface, escreva para quem nunca produziu música. Termo técnico vem com explicação curta.

## Decisões de arquitetura

Decisão técnica difícil de reverter ganha um registro em [docs/adr](docs/adr/README.md), no mesmo pull request. Só o dono do projeto muda o estado para "Aceita".
