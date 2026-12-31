# 0012. Pedido da IA com a música tocando

- Estado: Aceita
- Data: 2026-12-24

Completa o [ADR 0005](0005-pedido-da-ia-em-rascunho.md), que continua valendo: o pedido trabalha em um rascunho e entra no projeto como um passo só de desfazer.

## Perguntas para o dono do projeto

As respostas do dono do projeto estão registradas abaixo. Em 25/12/2026, ele pediu que o prazo da proposta dependa do tempo que falta da música, em vez de ser fixo. No mesmo dia, aprovou a conta de [Prazo da proposta](#prazo-da-proposta) e aceitou este registro.

| Pergunta | Opções | Resposta | Decisões |
| --- | --- | --- | --- |
| 1. O pedido era “toca X em seguida”, e a música mudou enquanto a IA pensava. O que fazer? | (a) X entra depois da que toca agora; (b) recusar e pedir de novo | **(a)**, X entra depois da que toca agora | 4 |
| 2. O pedido mexe em várias músicas, e uma delas já começou. O que fazer? | (a) Não aplicar nada, explicar e oferecer enviar de novo; (b) aplicar o resto | **Mistura de (a) e (b):** explicar o que já começou e oferecer a opção de aplicar o resto | 5 |
| 3. Sobrou um conflito causado só pelo app, como um arquivo que não abriu. O que fazer? | (a) Mostrar e oferecer enviar de novo; (b) refazer sozinho uma vez, gastando cota | **(a)**, mostrar e oferecer enviar de novo | 3 e 5 |
| 4. Com uma proposta esperando resposta, a ordem automática fica parada? | (a) Sim, até a pessoa responder; (b) só enquanto a IA trabalha, e a proposta pode vencer | **(a) com timer:** a ordem fica parada enquanto a IA trabalha e enquanto uma proposta espera resposta; toda proposta tem um timer visível, com prazo que depende do tempo que falta da música, e, ao expirar, é descartada | 7 |
| 5. Confirmar três regras provisórias da #45? São elas: aplicar um pedido apaga o refazer, como qualquer edição; o botão de desfazer o pedido só vale enquanto ele for o último passo; “desfaz o que você fez”, escrito no chat, aponta para o botão Desfazer | Confirmar ou mudar cada uma | **Confirmadas as três** | 10 |

## Contexto
O ADR 0005 supõe que só a pessoa muda o projeto durante o pedido. Na Sala, o app também muda: liga cada entrada da fila ao arquivo lido, passa músicas prontas à frente, tira arquivos que não abriram e remonta clipes. Além disso, a música avança enquanto a IA pensa.

Pela letra do ADR 0005, parte disso vira conflito sem a pessoa ter mexido em nada. E um pedido como “toca X em seguida” pode chegar quando a música de referência já acabou.

## Decisão
1. **O som nunca espera a IA.** O que já tocou, está tocando ou está para entrar não muda.
2. **O rascunho guarda só a intenção sobre a fila**, como mover, tirar ou adicionar. A mixagem é montada na aplicação, pela Sala, com a música no ponto em que estiver.
3. **O que o app faz sozinho não é conflito.** Valem ligar uma entrada ao arquivo lido, remontar clipes, passar uma música pronta à frente e tirar um arquivo que não abriu e que a IA também tirou. Montar ou desmontar um clipe fora da janela de 10 músicas montadas, sem trocar a mídia, também não conta como conflito: o app só preenche, troca ou limpa o `clipId`, mantendo o mesmo `mediaId`. Se a IA moveu essa música ou a usou como referência, continua sendo conflito. Trocar ou tirar uma ligação que já existia também.

   > **Nota de 25/12/2026:** “Se a IA moveu essa música ou a usou como referência, continua sendo conflito” fala do arquivo que não abriu e saiu da fila. Não fala da música em que o app só preencheu, trocou ou limpou o `clipId`, mantendo o mesmo `mediaId`: essa a IA pode mover ou usar como referência sem conflito.


   > **Nota de 27/12/2026 (#210):** o lugar que o Aleatório sorteia também não é conflito, porque ninguém pediu por ele. O sorteio acontece no rascunho, e a IA vê a ordem que vai entrar. Se a fila mudar antes de o pedido entrar, as sorteadas ocupam os lugares livres na mesma ordem: ficam de fora as que já começaram, saíram ou foram movidas pela pessoa, e uma música nova continua no fim. Se a pessoa já ligou ou desligou o modo do mesmo jeito, vale a ordem dela. Uma música que a IA moveu a pedido segue as regras de sempre.

4. **“Próxima” vale para a hora de aplicar.** Se a música de referência já tocou, a pedida entra depois da última que não pode mais mudar.
5. **Conflito não aplica nada sozinho.** Em conflito, nada entra automaticamente: o rascunho é descartado na hora, o que libera a fila e a ordem automática. O chat guarda o texto das mudanças e oferece enviar o pedido de novo. Se uma música que o pedido move ou tira já começou, ou entrou na janela que não pode mais mudar, o chat explica qual ou quais músicas já começaram e também oferece aplicar o resto, que é o que ainda pode mudar.
6. **O pedido espera o arraste**, tanto para abrir o rascunho quanto para aplicar. Aberto no meio de um arraste, ele guardaria um valor intermediário como origem e acusaria um conflito falso. O texto só vai ao agente depois que o rascunho abre.
7. **A ordem automática fica parada** enquanto a IA trabalha e enquanto uma proposta espera resposta. Toda proposta gerada recebe um timer visível no chat, com o [prazo](#prazo-da-proposta) calculado pelo tempo que falta da música; se a pessoa não responder a tempo, a proposta é descartada automaticamente e libera a fila e a ordem automática. O timer existe porque uma proposta depende muito do momento atual da mixagem: aceita tarde, ela já não valeria. Passar à frente de uma música ainda não lida continua, para evitar silêncio.
8. **Ações imediatas**, como tocar, pausar e ir para a próxima, rodam depois da aplicação, na ordem pedida, e param na primeira falha. As edições já aplicadas ficam. O desfazer não volta a reprodução. “Toca esta música agora” também a move no rascunho, para que o pedido continue sendo um passo só, inclusive com a primeira música parada.
9. **Parar vale até a aplicação.** Antes dela, parar ou recusar descarta tudo. Depois dela, o pedido terminou. A resposta lista o que ficou, inclusive as ações que rodaram antes de uma falha. Hoje isso cobre as ações imediatas. Trabalhos longos, como importar pela IA, ficam para a tarefa que os trouxer.

   > **Nota de 28/12/2026 (#507):** o mashup é o primeiro trabalho longo que a IA começa, e segue a decisão 8. A ferramenta confere tudo na chamada e responde na hora, mas o preparo só começa depois que o pedido entra, para a pessoa ainda poder recusar ou parar. Nesse ponto o pedido terminou: parar o pedido já não interrompe o preparo, que segue como o do botão até ficar pronto ou alguém o cancelar. Cancelar pela IA também espera o pedido entrar e só vale para o mashup que ela viu. A música nova entra depois, em um passo próprio do desfazer.

   > **Nota de 31/12/2026:** se a base do mashup está em outro lugar da fila, ela vai para logo depois da voz quando o pedido entra, no mesmo passo do desfazer ([ADR 0016](0016-musica-com-partes-separadas.md#mudança-de-31122026-todo-mashup-novo-liga-as-duas-músicas)). A IA avisa a pessoa antes, e a mudança aparece na proposta.

10. **Desfazer pelo chat** só vale enquanto o pedido for o último passo da pessoa. Passos automáticos do app não contam. Se o desfazer fosse pular o passo do pedido e alcançar uma edição anterior da pessoa, o chat recusa e explica.
11. **Trocar de projeto** descarta o pedido e encerra a sessão do agente. Cada projeto tem o próprio servidor MCP, com endereço e token novos, para que uma chamada atrasada nunca alcance o projeto seguinte.

### Prazo da proposta

Conta aprovada pelo dono do projeto:

> prazo = tempo até a próxima troca − 30 s, com mínimo de 20 s e máximo de 120 s

- **Tempo até a próxima troca:** do ponto em que a música está até o começo da transição seguinte. Na última música, até o fim dela.
- **Os 30 s de folga:** a ordem automática não muda mais a próxima música a menos de 30 s da troca. Com a folga, a proposta vence antes disso e a ordem ainda pode ser refeita.
- **Mínimo de 20 s:** é o tempo para ler a proposta quando a troca está perto. Se a música mudar nesse meio-tempo, valem as decisões 4 e 5.
- **Máximo de 120 s:** uma música longa não deixa a ordem automática parada por minutos. Vale também com nada tocando.
- O prazo é calculado uma vez, quando a proposta aparece. Pausar, pular ou voltar não muda a contagem, para o número na tela nunca saltar.

| Falta para a troca | Prazo |
| --- | --- |
| 3 min | 120 s |
| 1 min 30 s | 60 s |
| 1 min | 30 s |
| 40 s ou menos | 20 s |

### Decisões técnicas do orquestrador
Tomadas em 2026-12-24, no plano da #77, e já incluídas acima quando mudam o comportamento.

| Questão | Decisão |
| --- | --- |
| `play_song` cria um segundo passo de desfazer? | Não. A ferramenta também move a música no rascunho (decisão 8) |
| Onde fica o ciclo do pedido? | Em um módulo novo, `chat/`, que se testa sem janela |
| Quando descartar o rascunho em conflito? | Na hora (decisão 5) |
| Um servidor MCP para todos os projetos? | Não. Ele é recriado a cada projeto (decisão 11) |
| Como cumprir agora o critério do trabalho longo? | Pelas ações imediatas (decisão 9), sem criar um trabalho falso só para testar |
| Quem liga o app ao agente? | A interface `AgentLink`, entregue pela #76 antes do ciclo do pedido. Iniciar o agente não pode travar a thread de mensagens |

## Alternativas
- **Refazer o pedido sozinho em cada conflito:** gasta a cota da pessoa sem ela pedir.
- **Aplicar só a parte que coube sem perguntar:** o resultado pode não ser o que ela pediu ou aprovou.
- **Recusar tudo e obrigar a enviar de novo:** gasta a cota mesmo quando só uma música já começou e o resto ainda pode mudar.
- **Deixar a proposta esperando para sempre:** a fila e a ordem automática ficariam paradas, e uma proposta antiga poderia ser aceita fora do momento da mixagem.
- **Prazo fixo de 60 s para a proposta:** longo demais perto de uma troca e curto demais no começo de uma música.
- **Parar a Sala durante o pedido:** músicas prontas deixariam de entrar, e poderia haver silêncio.
- **Manter `play_song` em dois passos:** o pedido deixaria de ser o último passo, e o botão de desfazê-lo não funcionaria.
- **Pôr o ciclo do pedido em `app/`:** só daria para testar com a janela aberta.
- **Manter um servidor MCP e trocar o projeto por trás dele:** uma chamada antiga poderia mudar o projeto novo.

## Consequências
- Conflito passa a significar, quase sempre, que a pessoa mexeu na mesma coisa.
- A edição da pessoa durante o pedido não se perde: ou os dois cabem, ou o pedido não entra inteiro.
- Com uma proposta aberta, músicas novas esperam no fim da fila até a pessoa responder ou o timer vencer.
- Um pedido grande pode ser aplicado só em parte quando uma música já começou; a pessoa escolhe aplicar o resto ou enviar de novo, e enviar de novo gasta cota.
- Aplicar o resto pode deixar o projeto diferente do pedido original, porque a música que já começou fica de fora.
- Uma proposta não respondida a tempo vence, e o que ela mudaria naquele momento se perde.
- Ao trocar de projeto, o agente perde o contexto da conversa. As mensagens continuam na tela.
- `core/` continua sem conhecer `room/`: a Sala entrega a ele o ajuste do pedido e a lista de músicas que não podem mudar.
- Os conflitos causados pela Sala e o pulo no desfazer foram deduzidos do código, sem executar. A implementação começa por testes que os provem.
- A prévia da proposta precisa ser refeita quando a fila muda. O custo não foi medido.
- Só o ouvido confirma que uma mudança pedida perto de uma troca entra sem estalo nem salto.
