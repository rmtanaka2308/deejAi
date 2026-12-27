# Configurações, modelo e lugar do chat · RF-10, RF-11, RNF-09

Desenho da [#456](https://github.com/rmtanaka2308/deejAi/issues/456) (etapa 1) e do lugar do chat da [#455](https://github.com/rmtanaka2308/deejAi/issues/455). Abra o [protótipo](configuracoes.html) no navegador, dentro do repositório. A barra de cima escolhe a cena, a IA do guia e o sistema. Nada é instalado, verificado ou enviado de verdade.

## Decisões do dono do projeto em 27/12/2026

1. As configurações abrem em uma **janela** por cima da Sala.
2. "Aplicar direto" e "Aprovar antes" continuam no chat, e "Desligar sugestões" continua na fila.
3. Com o guia aberto, o app verifica sozinho quando a pessoa volta do Terminal.
4. O seletor de modelo segue o padrão do T3 Code.
5. O chat pode ficar embaixo ou ao lado da Sala, com tamanho ajustável nos dois.

**Fora desta versão:** um botão que instala a IA sozinho. O app passaria a baixar e executar um programa de outra empresa e responderia pelas falhas.

O dono do projeto aprovou o visual do chat ao lado e o do seletor de modelo em 27/12/2026.

## Configurações

Botão de engrenagem no fim do cabeçalho, sempre à vista. X ou Esc fecha e o foco volta ao botão. A janela mostra só as duas IAs, com o estado de cada uma, o botão do que falta ("Instalar", "Entrar" ou "Resolver") e "Verificar de novo".

O modelo não aparece aqui: o último escolhido no chat já vale para as próximas conversas, e um segundo lugar para escolher confundiria.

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

Se a pessoa clica em "Verificar de novo" e nada mudou, um aviso aparece no próprio passo. **Na verificação automática, nada mudou é silêncio:** ela pode ter voltado antes de o Terminal terminar. Uma verificação por vez. No protótipo, a automática só acontece depois de "Copiar". "Deu algum problema?" guarda a ajuda oficial e o comando com o caminho completo, para quando o Terminal não reconhece o programa.

**Codex hoje:** o app o bloqueia (`agent_not_released`), instalado ou não. Até ser liberado, ele aparece como "Ainda não liberado no deejAi", sem botão, porque instalar não adiantaria.

### Quando a janela aparece sozinha

| Situação | O que acontece |
| --- | --- |
| Abrir o app, tocar, montar a fila, abrir o chat | Nada. O chat mostra "Conecte uma IA para conversar." e "Conectar" |
| Enviar um pedido sem IA pronta | Abre no passo que falta. O texto do pedido fica guardado |
| Enviar enquanto o app ainda verifica | O chat diz "Verificando…". A janela só abre se faltar algo |
| A conta sai, o limite acaba ou a internet cai durante a conversa | Fica no chat. Para a conta, a linha ganha o botão "Entrar" |

A música nunca para. Terminar o guia não envia o pedido sozinho: a pessoa confere e aperta Enter.

### Comandos, conferidos em 27/12/2026

| | Claude Code | Codex |
| --- | --- | --- |
| Windows (PowerShell) | `irm https://claude.ai/install.ps1 \| iex` | `powershell -ExecutionPolicy ByPass -c "irm https://chatgpt.com/codex/install.ps1 \| iex"` |
| Linux | `curl -fsSL https://claude.ai/install.sh \| bash` | `curl -fsSL https://chatgpt.com/codex/install.sh \| sh` |
| Entrar | `claude auth login` | `codex login` |
| Atualizar | `claude update` | `codex update` |
| Conta | Plano pago do Claude (ou créditos no Console) | Conta do ChatGPT |
| Fontes | [instalação](https://code.claude.com/docs/en/setup), [guia do Terminal](https://code.claude.com/docs/en/terminal-guide), [comandos](https://code.claude.com/docs/en/cli-reference), [conta](https://code.claude.com/docs/en/authentication) | [instalação](https://learn.chatgpt.com/docs/codex/cli), [conta](https://learn.chatgpt.com/docs/auth), [comandos](https://developers.openai.com/codex/cli/reference), [planos](https://developers.openai.com/codex/pricing) |

Os caminhos completos da ajuda vêm da [solução de problemas do Claude Code](https://code.claude.com/docs/en/troubleshoot-install) e dos instaladores do Codex. O do Codex pergunta "Start Codex now?" no fim, por isso o guia pede para responder N.

## Modelo e esforço

O botão fica na linha de baixo do campo de escrever, com o nome do modelo e o esforço. Ele abre uma lista em três partes, na disposição do T3 Code:

- **IAs**, em ícones à esquerda. Uma que não está pronta fica apagada, com o sinal do que falta. Ao escolhê-la, a lista dá lugar ao estado e ao botão que abre o guia naquele passo.
- **Modelos**, com busca nas IAs prontas. Os antigos ficam em "Mostrar antigos". "Padrão" marca o que o próprio programa indica.
- **Esforço** do modelo escolhido, de Baixo a Máximo. Um modelo sem níveis diz isso.

Escolher um modelo passa o foco para o esforço e a lista continua aberta, até Esc ou um clique fora. Outro modelo da mesma IA vale do próximo pedido em diante e mantém a conversa. Outra IA começa uma conversa nova, avisada antes. Com isso, a escolha de agente sai da barra "Configurar" do chat, que fica só com "Mudanças", e "Trocar de agente" abre esta lista.

**Voltar ao padrão:** escolher de novo o esforço marcado desmarca, e a dica dele diz isso. Um modelo novo começa no esforço padrão dele, porque os níveis mudam de um modelo para outro.

**Espera da troca:** o programa tem 30 segundos para confirmar o modelo e o esforço, porque a versão mínima levou 7,5 segundos na primeira troca depois de abrir. Enquanto isso, o pedido aparece em andamento e "Parar" responde.

**Teclado:** a lista abre na busca. ↑ e ↓ andam, Enter escolhe, ← com a busca vazia vai às IAs, → vai ao esforço, Tab dá a volta nas três partes, Esc fecha e devolve o foco ao botão.

**O que ficou de fora do T3 Code:** favoritos, atalhos numerados, velocidade, permissões e "adicionar agente". Com duas IAs e poucos modelos, ocupariam espaço sem ajudar.

**Ícones:** desenhos próprios e genéricos. Não procurei a licença das marcas da Anthropic e da OpenAI, então nenhuma foi usada.

### De onde vem a lista

| | Claude Code | Codex |
| --- | --- | --- |
| Lista | Pedido `initialize` pela entrada do programa. A resposta traz `models`, com `value`, `displayName`, `supportedEffortLevels` e `resolvedModel` | `model/list` do `app-server`, com `displayName`, `supportedReasoningEfforts`, `defaultReasoningEffort` e `isDefault` |
| Escolher, em cada pedido | `set_model` e `apply_flag_settings` com `effortLevel` | `model` e `effort` no `turn/start`, que valem dali em diante |
| Fonte | [SDK](https://code.claude.com/docs/en/agent-sdk/typescript), [modelos e esforço](https://code.claude.com/docs/en/model-config), [comandos](https://code.claude.com/docs/en/cli-reference) | [app-server](https://learn.chatgpt.com/docs/app-server) |

Em 27/12/2026, perguntei aos programas instalados (Claude Code 2.1.358 e Codex 0.180.0), sem enviar pedido à IA. Os dois devolveram a lista, e o Claude Code aceitou a troca de modelo e de esforço, fora de uma conversa real. **Os nomes do protótipo são os daquele dia.** O app deve sempre perguntar, porque a lista muda com a conta e a versão, e nunca trazer nomes fixos.

**Por que não `--model` ao abrir (decisão de 27/12/2026):** a escolha vai com cada pedido, pela entrada do programa. Assim o nome nunca vira argumento de processo, a conversa continua ao trocar e um modelo recusado é percebido antes de o pedido sair. Sem escolha, nada é enviado além do pedido.

**Modelo guardado que sumiu da lista:** o app não troca sozinho. Ele bloqueia o envio, diz o motivo e oferece a lista, e o texto fica no campo.

**O que não achei ou exige cuidado:**

- A documentação do Claude Code descreve a lista e as trocas só pelo SDK. A ponte não o usa, e o formato cru das mensagens não está documentado: funciona hoje, mas pode mudar. Se falhar, mostrar só o modelo padrão, sem impedir a conversa. Usar o SDK seria dependência nova.
- O Claude Code não diz qual é o esforço padrão de cada modelo. Ele só está na documentação. Até a pessoa escolher, não enviar esforço e mostrar só o nome do modelo (o protótipo mostra "Médio", para dar a ideia).
- Nenhum dos dois documenta uma marca de modelo antigo. No Claude Code, os antigos vieram com `overflow`. No Codex, o campo `upgrade` indica um substituto.
- O Codex também oferece "Ultra", que usa subagentes, e "Persistent", para trabalhos longos. Não servem à Sala, então a lista os esconde, como qualquer nível desconhecido.

## Lugar e tamanho do chat · #455

- **Botão no alto do chat:** "Pôr o chat ao lado" ou "Pôr o chat embaixo". A troca mantém conversa, texto, foco e posição da leitura.
- **Ao lado é à direita**, na altura toda da janela. A fila começa pela esquerda, com nome e cor das músicas, e continua onde o olho já a procura. A Sala se comporta como em uma janela mais estreita.
- **Fechado, o chat é sempre a barra de baixo**, nos dois lugares. Assim a Sala recupera a largura toda.
- **Borda:** arrastar muda o tamanho e dois cliques voltam ao padrão. É um separador com foco: setas mudam 16 px, Home e End vão aos limites, Enter volta ao padrão.

| | Padrão | Mínimo | Máximo |
| --- | --- | --- | --- |
| Embaixo, altura | 300 px | 190 px | O que deixa 280 px para o cabeçalho e o som |
| Ao lado, largura | 400 px | 340 px | O que deixa 560 px para a Sala |

**Janela estreita:** abaixo de 900 px, ao lado não cabe (560 + 340). O chat vai para baixo e o botão fica apagado, com o motivo na dica. A escolha volta a valer quando a janela alargar. Cada lugar guarda o seu tamanho.

**Exceção ao tamanho escolhido:** embaixo, o aviso de músicas que já começaram pode ocupar mais altura, para os botões ficarem à vista.

**Nome da IA:** com menos de 440 px de largura, o nome sai do alto do chat, onde não cabe com os botões. Continua na lista de modelos.

**Só na Sala.** O [README](README.md) proíbe painel fixo ao lado da linha do tempo do Estúdio. Lá, o chat continua embaixo.

## Teclado, janela pequena e contraste

- Nas janelas, Tab não sai e Esc volta um nível. Elas seguram as teclas, como o `AlertDialog` de hoje. Senão, Espaço pausaria a música.
- O foco começa no que se usa: "Copiar", "Verificar de novo" depois de uma falha, "Conversar" no fim.
- Até 540 px, a janela ocupa quase tudo, o comando longo põe "Copiar" embaixo e só o passo atual mostra o nome. O meio rola e o botão principal fica sempre visível.
- Com movimento reduzido, nada anima. Menor contraste nas três superfícies: texto secundário 7,26:1, erro 6,20:1, borda de controle 4,81:1.

## Para as etapas de código

- **Codex sem reiniciar o app:** no Windows, a ponte só procura o Codex no PATH que o app recebeu ao abrir. O instalador o põe em `%LOCALAPPDATA%\Programs\OpenAI\Codex\bin`, então a verificação não o acharia. Procurar também ali, como já se faz com o Claude Code. No Linux, os dois vão para `~/.local/bin`, que pode faltar no PATH de um app aberto pelo menu.
- **Contrato:** `ChatProblem` leva só texto e botões. A tela precisa saber a causa (o código) e o sistema para escolher o passo. Faltam também a lista de modelos, o modelo e o esforço escolhidos.
- **Sala estreita ao lado do chat (feito na #455):** a regra de 760 px do `room.css` olha a largura da Sala, com `@container`, e não a da janela.
- **Mesma tecla, dois efeitos:** o Enter que envia o pedido não pode clicar no botão que recebe o foco na janela.
- Usar os componentes do shadcn/ui, conforme o [ADR 0011](../adr/0011-shadcn-ui-nas-telas-novas.md).

## O que veio do T3 Code

Estudado no [código aberto](https://github.com/pingdotgg/t3code) (MIT), sem copiar nada: a disposição do seletor de modelo, uma linha por agente com estado e um botão só, e passos numerados que avançam quando a verificação confirma. Diferença: lá a configuração aparece na primeira abertura. Aqui ela espera a pessoa pedir algo à IA, porque a Sala funciona sem ela.
