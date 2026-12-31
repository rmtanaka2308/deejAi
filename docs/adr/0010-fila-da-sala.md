# 0010. Onde vive a fila da Sala e quem monta o que vem depois

- Estado: Aceita
- Data: 2026-12-23

## Resumo

O que muda para quem usa:

- Você escolhe várias músicas, uma pasta ou arrasta tudo para a janela. Elas entram na fila na hora, antes de o app terminar de ler cada uma.
- Um arquivo que não abre sai da fila com um aviso que diz qual foi. As outras músicas continuam.
- Uma música passa para a outra sem silêncio, no ritmo, como diz o [ADR 0009](0009-transicao-entre-musicas.md). Quando não dá para alinhar as batidas, ou a música na nova velocidade não fica pronta a tempo, a troca dura 3 segundos: uma abaixa enquanto a outra sobe, cada uma na velocidade original.
- Uma música gravada baixa e outra gravada alta tocam com o mesmo volume, desde a primeira.
- O app escolhe a ordem e a refaz quando termina de analisar as músicas. A que você moveu fica onde você pôs.
- Mudar o que vem depois não corta a música que está tocando.
- Desfazer volta o que você fez, nunca só o que o app arrumou sozinho. De dez músicas adicionadas de uma vez, cada desfazer tira só a última que entrou.
- Depois da última música, o app para. Uma música nova continua dali, e Tocar recomeça do início.
- Se a fila acabar enquanto o app lê a próxima música, o som volta sozinho.

## O que o dono do projeto decidiu

Respostas de 2026-12-23. Ele aceitou o plano e mudou a primeira recomendação.

| Pergunta | Resposta |
| --- | --- |
| 1. Um desfazer tira tudo o que foi adicionado de uma vez? | **Não.** Tira só a última que entrou. Cada música é um passo, para sempre |
| 2. O que acontece quando a última música acaba? | O app para. Uma música nova continua dali, e Tocar recomeça do início |
| 3. Se o som parou porque a próxima ainda estava sendo lida, ele volta sozinho? | Sim |
| 4. O que ainda não funciona aparece na tela? | Não. Ficam escondidos o menu Projeto, as sugestões e, até o PR 4, o texto “Ordem automática” |
| 5. O app apaga as pastas de sessões antigas que não foram salvas? | Sim, ao abrir |

**Decisão do dono do projeto em 28/12/2026 (#529).** Se a última música acabar enquanto o app prepara um mashup, a Sala avisa que o som volta sozinho. O mashup toca do começo assim que entra na fila. Se outra música ficar pronta antes, ela toca primeiro.

Pausar antes ou durante a espera impede a retomada automática. Se o preparo falhar ou for cancelado pela tela ou pelo chat, o app só continua esperando se houver outra música a caminho. Quando a espera termina, o aviso some. Com o som parado no fim da fila, Tocar recomeça do início, mesmo que o mashup ainda esteja em preparo.

> **Nota de 31/12/2026:** desde a decisão do dono do projeto nesse dia, todo mashup novo toca entre a voz e a base ([ADR 0016](0016-musica-com-partes-separadas.md#mudança-de-31122026-todo-mashup-novo-liga-as-duas-músicas)). Ele nunca é o que falta depois da última música, então a fila não espera mais por ele no fim. Continua a espera pela música que está sendo lida.

## Contexto

Hoje o app toca duas músicas, e quem monta a troca é a interface. A Sala precisa de uma fila que aceite músicas ainda não lidas, a mesma música duas vezes e mudanças com o som tocando. A página pode recarregar no meio de tudo isso.

## Decisão

**A fila fica no projeto.** É uma lista `queue` com todas as músicas da Sala, na ordem, inclusive as que já tocaram. Cada entrada tem `id` próprio, nome do arquivo, se está fixa e, quando existirem, a mídia e o clipe dela. A entrada nasce no gesto da pessoa e recebe a mídia depois, em um passo automático. Qual música toca agora sai da posição da reprodução, então a troca de música não é uma edição.

**O que é salvo:** ordem, lugares fixos, nomes e clipes montados. **O que não é:** análises, motivo da ordem, avisos, andamento da leitura, posição e a pasta de origem do arquivo. Ao abrir um projeto, a entrada que ficou sem mídia sai com um aviso.

**Quem monta é o módulo novo `room/`, em C++.** A tela, o arraste e, mais tarde, o chat pedem tudo a ele, e ele muda o projeto só pelo barramento:

- Uma conta só compara a fila com o que está montado e envia a diferença. Ela não toca no que já foi ouvido nem no que começa em menos de 2 segundos.
- A diferença vai junto com a edição da pessoa ou, se a causa foi uma análise ou leitura que terminou, como passo automático.
- Ficam montadas até 10 músicas à frente, como no ADR 0009.
- Uma função só monta “desta música para a próxima” (`arrange`, em `room/Timeline.cpp`), com o que o módulo `mix/` responde. As respostas ficam guardadas, porque cada uma leva cerca de 1 ms. Em cada volta a Sala pede no máximo 5 novas, começando pelas músicas que tocam antes.
- Se a próxima entra no ritmo é decidido 2,5 segundos antes da primeira das duas trocas possíveis. Até ali o projeto pede o arquivo na nova velocidade. Sem o arquivo nessa hora, fica a troca de 3 segundos, e nunca silêncio. Voltar na música abre a decisão de novo.
- O que o app remonta sozinho é passo automático, e não acontece quando nada do que se ouve mudaria. Assim um projeto salvo não aparece como alterado à toa.

**O estado chega pronto à tela.** O C++ envia o `RoomState` que a tela aprovada já usa, pelo evento `roomChanged`, e responde a `readRoom` quando a página recarrega. O evento leva o estado inteiro, e a página reaproveita os objetos que não mudaram, como já faz com o projeto, para não redesenhar a fila toda. A posição continua vindo de `readTransport`. As ações da tela viram uma operação `room`.

**O volume igual vem da leitura do arquivo.** A importação já passa pela música inteira, então mede ali o volume dela, em cerca de 0,1 segundo, e diz qual ganho a leva ao alvo de −14 LUFS. A Sala põe esse ganho no volume da faixa, no mesmo passo que monta a música. A análise das batidas também mede, mas termina muitos segundos depois, com a primeira já tocando, e mudar o volume no meio dela se ouviria.

**Desfazer uma música de cada vez.** Cada música entra na fila em um passo da pessoa, antes de ser lida, então desfazer tira a última que entrou, lida ou não. Os arquivos são lidos depois, um por vez, na ordem da fila, e tirar uma música que ainda não foi lida cancela a leitura.

Ler e montar são passos automáticos, e desfazer leva junto os que vieram depois da edição. A revisão da Sala repõe no mesmo desfazer as músicas que continuam na fila, com a mesma mídia, o mesmo clipe e o mesmo volume. Para isso, ela guarda na memória o que aprendeu ao ler, enquanto o app está aberto, e nenhum arquivo é lido de novo. Um passo que não mudaria nada na tela é pulado, como o da música cujo arquivo não abriu.

Se chega a vez de uma música e a que está antes dela ainda não foi lida, a que está pronta passa na frente, também na fila do projeto.

**Apagar pastas de sessões antigas.** Um engano aqui apagaria algo da pessoa, então a limpeza é estreita:

- Só apaga pastas dentro de `deejAi/Projects`, criadas pelo app e com nome de UUID. Nunca segue atalhos.
- Nunca apaga uma pasta com `projeto.json` nem uma em uso por outra janela. Hoje o app não tranca a pasta dele, então passa a trancar, com o `FolderLock` de `storage/`.
- Roda fora da thread de mensagens, para não atrasar a abertura.
- Os testes usam uma pasta temporária, nunca a do usuário.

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
- Mudar de lugar ou tirar uma música que ainda está sendo lida entra no desfazer, como com as outras.
- Uma entrada que chega por comando sem mídia sai com um aviso, porque o projeto não guarda onde está o arquivo.
- Por enquanto, a fila aceita até 100 músicas, porque cada uma ocupa cerca de 92 MB por 4 minutos. Um aviso diz que as outras ficaram de fora, sem dizer quantas, porque a busca em uma pasta para no limite. O PR 5 pode trocar por algo melhor.
- Com a música tocando, desfazer é recusado quando apagaria algo já ouvido, com o texto já aprovado na tela.
- A troca dura no máximo metade de cada música, então uma música de 2 segundos entra e sai em 1 segundo e também é ouvida.
- O final em silêncio de um arquivo é pulado quando a análise dele está pronta, senão a troca cairia no vazio (PR 1). Conta como silêncio o que fica abaixo de −60 dBFS, medido de meio em meio segundo. Um final que some devagar ainda pode deixar a troca mais fraca, até o PR 6.
- A tela provisória sai inteira no PR 2b, com `player.ts`, `arrangement.ts` e os testes delas, inclusive o caso de `session.acceptance` que troca uma das duas músicas. O que a Sala também faz ganha teste novo: falta de saída de som, página recarregada, escolha de arquivo cancelada e leitura da posição. Saem com ela, porque o desenho aprovado da Sala não tem: pular para um ponto da música, o botão Parar e a versão do app na tela. A falta de saída de som passa a aparecer só ao apertar Tocar.
- O arraste não foi testado no Linux. Lá os botões continuam funcionando.

## Divisão em pull requests

| PR | Entrega | Espera por | Linhas |
| --- | --- | --- | --- |
| 1 | `room/`: várias músicas na ordem de chegada, troca de 3 s, silêncio do fim pulado, tocar, pausar, próxima, mover, remover, desfazer e avisos. Nada muda na tela nem no contrato | Nada | ~2.200, metade delas de testes |
| – | Entrada de arquivos, só em C++ (`app/SongFiles.*`): vários de uma vez, pasta e arraste. Com outro agente | Nada | – |
| 2a | O contrato (`readRoom`, as ações e o evento `roomChanged`), com os tipos do estado em `core/`, e o cliente da tela em `ui/`. Com outro agente | O `Room.h` do PR 1 | ~500 |
| 2b | **O primeiro para abrir e usar.** A tela da Sala no lugar da provisória, ligada ao `Room` e à entrada de arquivos. O que falta fica escondido | 1, 2a e a entrada de arquivos | ~500, e ~1.000 apagadas |
| 2c | A limpeza das pastas de sessões antigas | 2b | ~250 |
| 2d | Volume igual, medido na importação | 2b | ~150 |
| 3 | A fila no projeto: modelo, comandos, contrato, evento de mudança e salvamento, com a importação como passo automático (`core/JobManager`). Pode ir para outro agente | 2b | ~1.200 |
| 4 | Ordem automática e lugar fixo | 3; em `media/`, ler a análise completa | ~900 |
| 5 | Fila longa, próxima música que não ficou pronta e o teste das 10 músicas | 4 | ~500 |
| 6 | Troca no ritmo e na velocidade do ADR 0009, com o `mix/` | 5, #70 e a parte 2 do #69 | ~300 |

As linhas incluem os testes. A conta do PR 3 vem da ficha da transição, que tem 1.199 com uma lista e dois comandos. As dos PRs 2a, 2b e 4 a 6 ainda são palpite.
