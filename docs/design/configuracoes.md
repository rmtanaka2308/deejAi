# Configurações e guia da IA · RF-11, RNF-09

Etapa 1 da [#456](https://github.com/rmtanaka2308/deejAi/issues/456): só o desenho. **Espera a aprovação do dono do projeto.** Abra o [protótipo](configuracoes.html) no navegador, dentro do repositório. A barra de cima escolhe a cena, a versão, a IA e o sistema. Nada é instalado nem verificado de verdade.

## Tela de configurações

- **Abrir:** botão de engrenagem no fim do cabeçalho, sempre à vista. O botão "Configurar" do chat e "Trocar de agente" abrem a mesma tela, e a barra de opções de dentro do chat sai.
- **Fechar:** X, seta ou Esc. O foco volta para quem abriu. Cada escolha vale na hora, sem botão de salvar.

| Grupo | O que tem | Hoje fica em |
| --- | --- | --- |
| Assistente IA | Qual IA responde, o estado de cada uma e "Verificar de novo" | Barra do chat e `ChatSetup.tsx` |
| Mudanças da IA | "Aplicar direto" ou "Aprovar antes" | Barra do chat |
| Fila | "Sugerir a próxima música" | Botão de texto na fila |

Só dá para escolher uma IA pronta. As outras mostram o botão do que falta: "Instalar", "Entrar" ou "Resolver". Com conversa aberta, manter o aviso atual "Trocar de agente começa uma conversa nova." (o protótipo não tem conversa e não o mostra).

**Duas versões, para o dono do projeto escolher:**

- **A · Janela (recomendada).** Abre por cima da Sala. É a mesma janela do guia, cabe inteira em 540 × 620 e abre igual vindo do cabeçalho ou do chat. Em troca, é preciso fechá-la para mexer no som.
- **B · No lugar da fila.** Como o mashup. Pausa e volume continuam à mão, mas a fila some e, em janela pequena, é preciso rolar.

## Guia para instalar

Três passos no topo: Instalar, Entrar, Pronto. O app já sabe o sistema e mostra só o comando dele.

| Estado | O que aparece | Códigos de `bridge/errors.ts` |
| --- | --- | --- |
| Escolher | "Qual IA você quer usar?", só se nenhuma foi escolhida e houver mais de uma liberada | |
| Não instalada | Abrir o Terminal, copiar o comando, esperar a frase de fim | `agent_not_installed` |
| Instalada, sem conta | Abrir um Terminal **novo**, copiar o comando, entrar pelo navegador | `not_logged_in` |
| Verificando | O botão gira e o passo continua na tela. "Procurando o Claude Code…" ocupa a janela só quando ainda não se sabe o estado | |
| Pronta | "Tudo pronto" e "Conversar com o Claude Code", que escolhe essa IA e volta ao pedido | |
| Erro com conserto no Terminal | O motivo e o comando de atualizar | `agent_outdated` |
| Outro erro | O motivo, a dica que a ponte já escreve e "Verificar de novo" | `agent_not_responding`, `windows_cmd_unsupported`, `windows_shell_missing`, `account_blocked`, `agent_error` |

Se a verificação não encontra nada, um aviso aparece no próprio passo e o foco fica no botão. "Deu algum problema?" guarda a ajuda oficial e o comando com o caminho completo, para quando o Terminal não reconhece o programa.

**Codex hoje:** o app o bloqueia (`agent_not_released`), instalado ou não. Até ser liberado, a linha diz "Ainda não liberado no deejAi", sem botão, porque instalar não adiantaria. As telas do Codex ficam prontas para depois.

## Quando a janela aparece sozinha

| Situação | O que acontece |
| --- | --- |
| Abrir o app, tocar, montar a fila, abrir o chat | Nada. O chat mostra só "Conecte uma IA para conversar." e "Conectar" |
| Enviar um pedido sem IA pronta | Abre no passo que falta. O texto do pedido fica guardado |
| Enviar enquanto o app ainda verifica | O chat diz "Verificando…". A janela só abre se faltar algo |
| A conta sai, o limite acaba ou a internet cai durante a conversa | Fica no chat. Para a conta, a linha ganha o botão "Entrar" |

A música nunca para. Terminar o guia não envia o pedido sozinho: a pessoa confere e aperta Enter.

## Comandos, conferidos em 27/12/2026

| | Claude Code | Codex |
| --- | --- | --- |
| Windows (PowerShell) | `irm https://claude.ai/install.ps1 \| iex` | `powershell -ExecutionPolicy ByPass -c "irm https://chatgpt.com/codex/install.ps1 \| iex"` |
| Linux | `curl -fsSL https://claude.ai/install.sh \| bash` | `curl -fsSL https://chatgpt.com/codex/install.sh \| sh` |
| Entrar | `claude auth login` | `codex login` |
| Atualizar | `claude update` | `codex update` |
| Conta | Plano pago do Claude (ou créditos no Console) | Conta do ChatGPT |
| Fontes | [instalação](https://code.claude.com/docs/en/setup), [guia do Terminal](https://code.claude.com/docs/en/terminal-guide), [comandos](https://code.claude.com/docs/en/cli-reference), [conta](https://code.claude.com/docs/en/authentication) | [instalação](https://learn.chatgpt.com/docs/codex/cli), [conta](https://learn.chatgpt.com/docs/auth), [comandos](https://developers.openai.com/codex/cli/reference), [planos](https://developers.openai.com/codex/pricing) |

Os caminhos completos da ajuda vêm da [solução de problemas do Claude Code](https://code.claude.com/docs/en/troubleshoot-install) e dos instaladores do Codex. O do Codex pergunta "Start Codex now?" no fim, por isso o guia pede para responder N.

## Teclado e janela pequena

- Tab não sai da janela. Esc volta um nível: guia, configurações, Sala. Setas trocam as opções e Espaço liga a chave.
- O foco começa no que se usa: a IA escolhida, "Copiar", "Verificar de novo" depois de uma falha, "Conversar" no fim.
- A janela segura as teclas, como o `AlertDialog` de hoje. Senão, Espaço pausaria a música.
- Até 760 px, a versão B vira uma coluna. Até 540 px, a janela ocupa quase tudo, o comando longo põe "Copiar" embaixo e só o passo atual mostra o nome. O meio rola e o botão principal fica sempre visível.
- Com movimento reduzido, nada anima. Menor contraste nas três superfícies: texto secundário 7,26:1, erro 6,20:1, borda de controle 4,81:1.

## Para a etapa 2

- **Codex sem reiniciar o app:** no Windows, a ponte só procura o Codex no PATH que o app recebeu ao abrir. O instalador o põe em `%LOCALAPPDATA%\Programs\OpenAI\Codex\bin`, então "Verificar de novo" não o acharia. Procurar também ali, como já se faz com o Claude Code. No Linux, os dois vão para `~/.local/bin`, que pode faltar no PATH de um app aberto pelo menu.
- **Contrato:** `ChatProblem` leva só texto e botões. A tela precisa saber a causa (o código) e o sistema para escolher o passo.
- **Sugestões:** não achei onde essa escolha é guardada entre uma abertura e outra. Numa tela de configurações, espera-se que fique.
- **Mesma tecla, dois efeitos:** o Enter que envia o pedido não pode clicar no botão que recebe o foco na janela.
- Usar o Dialog, o RadioGroup e o Switch do shadcn/ui, conforme o [ADR 0011](../adr/0011-shadcn-ui-nas-telas-novas.md).

## O que veio do T3 Code

Estudado no [código aberto](https://github.com/pingdotgg/t3code) (MIT), sem copiar nada: uma linha por agente com estado e um botão só, passos numerados que avançam quando a verificação confirma, e o comando à vista. Diferenças: lá o app instala sozinho quando pode, e a configuração aparece na primeira abertura. Aqui ela espera a pessoa pedir algo à IA, porque a Sala funciona sem ela.

## Perguntas para o dono do projeto

1. **A ou B?** Recomendo a A.
2. **O botão "Desligar sugestões" sai da fila?** Recomendo que sim: fica só nas configurações e a Sala perde um texto.
3. **Verificar sozinho quando a pessoa volta do Terminal para o app?** Recomendo que sim, só com o guia aberto. Economiza um clique.
4. **Um botão que instala sozinho?** Recomendo deixar para depois. Seria mais fácil para quem nunca abriu um Terminal, mas o deejAi passaria a baixar e executar um programa de outra empresa, responderia pelas falhas e poderia alarmar o antivírus. Um meio-termo é um botão que só abre o Terminal.
