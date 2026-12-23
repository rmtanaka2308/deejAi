# 0010. Onde vive a fila da Sala e quem monta o que vem depois

- Estado: Proposta
- Data: 2026-12-23

## Resumo

O que muda para quem usa:

- Você escolhe várias músicas, uma pasta ou arrasta tudo para a janela. Elas entram na fila na hora, antes de o app terminar de ler cada uma.
- Um arquivo que não abre sai da fila com um aviso que diz qual foi. As outras músicas continuam.
- Uma música passa para a outra sem silêncio. Por enquanto a troca dura 3 segundos: uma abaixa enquanto a outra sobe, cada uma na velocidade original. A troca no ritmo do [ADR 0009](0009-transicao-entre-musicas.md) entra depois, no mesmo lugar.
- O app escolhe a ordem e a refaz quando termina de analisar as músicas. A que você moveu fica onde você pôs.
- Mudar o que vem depois não corta a música que está tocando.
- Desfazer volta o que você fez, nunca só o que o app arrumou sozinho. Dez músicas adicionadas de uma vez saem com um desfazer.

## Contexto

Hoje o app toca duas músicas, e quem monta a troca é a interface. A Sala precisa de uma fila que aceite músicas ainda não lidas, a mesma música duas vezes e mudanças com o som tocando. A página pode recarregar no meio de tudo isso.

## Decisão

**A fila fica no projeto.** É uma lista `queue` com todas as músicas da Sala, na ordem, inclusive as que já tocaram. Cada entrada tem `id` próprio, nome do arquivo, se está fixa e, quando existirem, a mídia e o clipe dela. A entrada nasce no gesto da pessoa e recebe a mídia depois, em um passo automático. Qual música toca agora sai da posição da reprodução, então a troca de música não é uma edição.

**O que é salvo:** ordem, lugares fixos, nomes e clipes montados. **O que não é:** análises, motivo da ordem, avisos, andamento da leitura, posição e a pasta de origem do arquivo. Ao abrir um projeto, a entrada que ficou sem mídia sai com um aviso.

**Quem monta é o módulo novo `room/`, em C++.** A tela, o arraste e, mais tarde, o chat pedem tudo a ele, e ele muda o projeto só pelo barramento:

- Uma conta só compara a fila com o que está montado e envia a diferença. Ela não toca no que já foi ouvido nem no que começa em menos de 2 segundos.
- A diferença vai junto com a edição da pessoa ou, se a causa foi uma análise ou leitura que terminou, como passo automático.
- Ficam montadas até 10 músicas à frente, como no ADR 0009.
- Uma função só monta “desta música para a próxima”. Hoje ela faz os 3 segundos; é ali que o módulo `mix/` entra.

**O estado chega pronto à tela.** O C++ envia o `RoomState` que a tela aprovada já usa, pelo evento `roomChanged`, e responde a `readRoom` quando a página recarrega. O evento leva o estado inteiro, e a página reaproveita os objetos que não mudaram, como já faz com o projeto, para não redesenhar a fila toda. A posição continua vindo de `readTransport`. As ações da tela viram uma operação `room`.

**Arrastar arquivos.** A página não recebe o caminho deles. No teste feito no Windows, com o WebView2 e o JUCE do projeto, isto funcionou para arquivo e pasta, com acentos: a página avisa que um arraste entrou, o C++ põe por cima dela uma janela quase transparente do JUCE, e essa janela recebe os caminhos completos. Usa só funções públicas. Remover o receptor de arraste do WebView2 não serviu, porque a página continuou recebendo os arquivos depois de recarregar.

## Alternativas

| Alternativa | Por que não |
| --- | --- |
| Fila só na memória | Perde a ordem ao fechar, e o desfazer não a alcança |
| Fila deduzida dos clipes | Não guarda música ainda não lida nem lugar fixo, e exige montar tudo: o ADR 0009 mediu de 120 a 170 ms por mudança com 202 faixas, contra 30 a 53 ms com 42 |
| Guardar só as que ainda vão tocar | Cada troca de música viraria uma edição |
| Montar na interface | Para quando a página recarrega, e o chat não teria como usar |
| A página juntar projeto, análises e trabalhos | O projeto já chega atualizado à página, mas não diz o BPM de cada música, o andamento da leitura, os avisos nem por que uma ação está bloqueada. A página repetiria em TypeScript regras que o C++ já precisa ter |

## Consequências

- O formato do projeto e o contrato ganham a fila e os comandos `add_to_queue`, `move_in_queue` e `remove_from_queue`.
- Até a fila entrar no projeto (PR 3), a ordem vem dos clipes e cada música adicionada é um passo de desfazer.
- Com a música tocando, desfazer é recusado quando apagaria algo já ouvido, com o texto já aprovado na tela.
- O final em silêncio de um arquivo precisa ser pulado, senão a troca cairia no vazio.
- A tela provisória sai inteira no PR 2, com `player.ts`, `arrangement.ts` e os testes delas, inclusive o caso de `session.acceptance` que troca uma das duas músicas. O que a Sala também faz ganha teste novo: falta de saída de som, página recarregada, escolha de arquivo cancelada e leitura da posição.
- O arraste não foi testado no Linux. Lá os botões continuam funcionando.

## Divisão em pull requests

| PR | Entrega | Espera por | Linhas |
| --- | --- | --- | --- |
| 1 | `room/`: várias músicas na ordem de chegada, troca de 3 s, tocar, pausar, próxima, mover, remover, desfazer e avisos. Nada muda na tela nem no contrato | Nada | ~1.100, com 562 já escritas |
| 2 | **O primeiro para abrir e usar.** A tela da Sala no lugar da provisória, com vários arquivos, pasta e arraste, e as operações dela no contrato. O que falta fica escondido | 1. A ficha da transição (F1-18), que muda os mesmos arquivos do contrato, e a #183 são desejáveis | ~900, e ~1.000 apagadas |
| 3 | A fila no projeto: modelo, comandos, contrato, evento de mudança e salvamento | 2 e a ficha da transição | ~1.200 |
| 4 | Ordem automática, lugar fixo, um desfazer por gesto e volume igual | 3; em `media/`, ler a análise completa; em `core/JobManager`, a importação como passo automático | ~900 |
| 5 | Fila longa, próxima música que não ficou pronta e o teste das 10 músicas | 4 | ~500 |
| 6 | Troca no ritmo e na velocidade do ADR 0009, com o `mix/` | 5, #70, #183 e a parte 2 do #69 | ~300 |

As linhas incluem os testes. A conta do PR 3 vem da ficha da transição, que tem 1.199 com uma lista e dois comandos. As dos PRs 4 a 6 ainda são palpite.
