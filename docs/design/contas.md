# Contas da IA · RF-11 e RNF-09

Parte da [#574](https://github.com/rmtanaka2308/deejAi/issues/574). Desenho e regras aprovados pelo dono do projeto em 29/12/2026. Abra o [protótipo](contas.html) e feche a janela para mudar de cena no topo. Recarregar restaura os exemplos. Só os controles de contas estão ativos. A pasta, a entrada pelo navegador, a verificação e a retomada são simuladas.

## Onde trocar

A engrenagem e o nome junto ao modelo abrem a mesma janela. Como na lista de provedores do [T3 Code](https://github.com/pingdotgg/t3code/tree/main/apps/web/src/components/settings), cada conta tem nome, cor e controle próprio. Aqui os grupos são Claude Code e Codex. A escolha vale na hora para todo o computador, inclusive ao abrir outro projeto. Não muda o arquivo da música.

A [lista de modelos](configuracoes.md) continua com busca e esforço. Ao escolher outro programa, mostrar suas contas disponíveis e pedir uma escolha explícita. Ao trocar, atualizar a lista de modelos da conta nova. Se faltar o modelo guardado, preservar o texto e pedir outro modelo. O protótipo antecipa o Codex liberado. Até lá, manter “Ainda não liberado no deejAi” e excluir suas contas das sugestões.

## Lista

“Padrão” identifica a pasta original de cada programa. “✓ Em uso” marca uma só conta, mesmo se ela perder a conexão. Cada linha mostra nome, pasta, Ligada ou Desligada e o último estado conhecido. A bolinha usa uma das quatro cores de faixa. Nenhuma ação depende de reconhecer uma cor.

| Estado | Ação |
| --- | --- |
| Conectada | “Usar” se estiver ligada e fora de uso |
| Sem login | “Entrar” abre o guia na conta certa |
| Programa não instalado | “Instalar” abre o [guia do sistema](configuracoes.md) |
| Pasta não encontrada | “Escolher pasta” abre a edição |
| Verificando… | Esperar a resposta antes de oferecer a troca |
| Erro na conexão | “Resolver” mostra o motivo, a dica do programa e nova tentativa |

“Verificar de novo” consulta as ligadas. “Desligar” retira a conta das opções até “Ligar”. A conta em uso não tem desligamento nem remoção. A padrão nunca tem remoção. “Editar” permite mudar nome e cor. A pasta padrão é fixa, e é preciso trocar de conta antes de mudar a pasta em uso, para evitar interromper um pedido ao salvar.

## Adicionar e conectar

1. Escolher o programa, dar um nome e escolher uma cor. Sugerir a próxima pasta livre, como `.claude_conta2`. “É onde o programa guarda esta conta. Use uma pasta diferente para cada conta.”
2. “Escolher pasta…” abre a janela do sistema, onde também se pode criar uma pasta. Aceitar o caminho digitado. Recusar nome vazio, caminho vazio e repetição no mesmo programa. Explicar o erro junto ao campo e manter os demais valores.
3. “Adicionar e conectar” verifica primeiro. Se a conta já estiver conectada, ir a “Tudo pronto”. Se faltar o programa, seguir Instalar → Entrar → Pronto. Na entrada, propor “Abrir Claude Code” ou “Abrir Codex” já configurado para a pasta selecionada. “Quando o navegador abrir, escolha a conta certa e autorize a entrada. Depois volte aqui.” Só o programa externo faz a entrada. Abrir um terminal na pasta por si só não seleciona a conta. A ponte precisa indicar a pasta de configuração ao programa. O deejAi nunca lê, copia ou guarda o login.
4. Verificar ao voltar. Se ainda faltar a entrada, manter o passo e oferecer “Verificar de novo”. Quando pronta, oferecer “Usar esta conta” e “Voltar à lista”. Adicionar por si só não troca a conta.

“Remover da lista” abre “Remover Trabalho?” com “A conta sai só da lista. A pasta e o login ficam no computador.” Cancelar volta à edição.

## Cota e troca

Antes de “Usar”, mostrar “Trocar de conta recomeça a conversa e cancela o pedido em andamento. O que já entrou no projeto fica.” Um clique troca sem confirmar de novo. Não repetir o pedido nem interromper a música.

- [Chat](contas.html?scene=chat) — “A cota de Pessoal acabou.” e “Usar Trabalho”.
- [Modo automático](contas.html?scene=auto) — “Modo automático · Parado” e “Usar Trabalho e ligar de novo”. Só religar depois de confirmar a troca. Em caso de falha, manter parado e explicar o motivo.
- Preferir outra conta ligada e conectada do mesmo programa, depois a primeira disponível do outro. Nunca sugerir uma conta com cota sabidamente esgotada. Sem alternativa no [chat](contas.html?scene=alone) ou na [barra](contas.html?scene=paused), oferecer “Adicionar conta”. No segundo caso, terminar o guia com “Usar e ligar de novo”.

## Teclado e espaço

A janela recebe o foco no título. Tab e Shift+Tab percorrem os controles dentro dela. Enter ativa o botão ou envia o formulário, Espaço ativa o botão em foco e as setas mudam programa e cor. Esc volta um nível ou fecha a lista. Fechar devolve o foco ao acionador, ou ao nome atualizado após a troca. Anunciar a conta em uso sem mover o foco para o aviso.

A janela tem até 660 px. Em 540 px, os botões passam para baixo dos dados. Caminhos e avisos quebram linha. A janela rola na vertical. O chat lateral mantém o aviso dentro da conversa e passa para baixo quando a Sala não cabe. A cena [Problemas de conexão](contas.html?scene=issues) reúne os estados menos comuns.
