# 0012. Pedido da IA com a música tocando

- Estado: Proposta
- Data: 2026-12-24

Completa o [ADR 0005](0005-pedido-da-ia-em-rascunho.md), que continua valendo: o pedido trabalha em um rascunho e entra no projeto como um passo só de desfazer.

## Perguntas para o dono do projeto

As decisões abaixo já supõem as respostas recomendadas. Uma resposta diferente muda este texto antes do aceite.

| Pergunta | Opções | Recomendação | Decisões |
| --- | --- | --- | --- |
| 1. O pedido era “toca X em seguida”, e a música mudou enquanto a IA pensava. O que fazer? | (a) X entra depois da que toca agora; (b) recusar e pedir de novo | **(a)** | 4 |
| 2. O pedido mexe em várias músicas, e uma delas já começou. O que fazer? | (a) Não aplicar nada, explicar e oferecer enviar de novo; (b) aplicar o resto | **(a)** | 5 |
| 3. Sobrou um conflito causado só pelo app, como um arquivo que não abriu. O que fazer? | (a) Mostrar e oferecer enviar de novo; (b) refazer sozinho uma vez, gastando cota | **(a)** | 3 e 5 |
| 4. Com uma proposta esperando resposta, a ordem automática fica parada? | (a) Sim, até a pessoa responder; (b) só enquanto a IA trabalha, e a proposta pode vencer | **(a)** | 7 |
| 5. Confirmar três regras provisórias da #45? São elas: aplicar um pedido apaga o refazer, como qualquer edição; o botão de desfazer o pedido só vale enquanto ele for o último passo; “desfaz o que você fez”, escrito no chat, aponta para o botão Desfazer | Confirmar ou mudar cada uma | **Confirmar as três** | 10 |

## Contexto
O ADR 0005 supõe que só a pessoa muda o projeto durante o pedido. Na Sala, o app também muda: liga cada entrada da fila ao arquivo lido, passa músicas prontas à frente, tira arquivos que não abriram e remonta clipes. Além disso, a música avança enquanto a IA pensa.

Pela letra do ADR 0005, parte disso vira conflito sem a pessoa ter mexido em nada. E um pedido como “toca X em seguida” pode chegar quando a música de referência já acabou.

## Decisão
1. **O som nunca espera a IA.** O que já tocou, está tocando ou está para entrar não muda.
2. **O rascunho guarda só a intenção sobre a fila**, como mover, tirar ou adicionar. A mixagem é montada na aplicação, pela Sala, com a música no ponto em que estiver.
3. **O que o app faz sozinho não é conflito.** Valem ligar uma entrada ao arquivo lido, remontar clipes, passar uma música pronta à frente e tirar um arquivo que não abriu e que a IA também tirou. Se a IA moveu essa música ou a usou como referência, continua sendo conflito. Trocar ou tirar uma ligação que já existia também.
4. **“Próxima” vale para a hora de aplicar.** Se a música de referência já tocou, a pedida entra depois da última que não pode mais mudar.
5. **Tudo ou nada.** Se uma música que o pedido move ou tira já começou, nada entra, e o chat diz qual foi. Em conflito, o rascunho é descartado na hora, o que libera a fila e a ordem automática. O chat guarda o texto das mudanças e oferece enviar de novo.
6. **O pedido espera o arraste**, tanto para abrir o rascunho quanto para aplicar. Aberto no meio de um arraste, ele guardaria um valor intermediário como origem e acusaria um conflito falso. O texto só vai ao agente depois que o rascunho abre.
7. **A ordem automática fica parada** do início do pedido até ele entrar ou ser descartado, inclusive enquanto uma proposta espera resposta. Passar à frente de uma música ainda não lida continua, para evitar silêncio.
8. **Ações imediatas**, como tocar, pausar e ir para a próxima, rodam depois da aplicação, na ordem pedida, e param na primeira falha. As edições já aplicadas ficam. O desfazer não volta a reprodução. “Toca esta música agora” também a move no rascunho, para que o pedido continue sendo um passo só, inclusive com a primeira música parada.
9. **Parar vale até a aplicação.** Antes dela, parar ou recusar descarta tudo. Depois dela, o pedido terminou. A resposta lista o que ficou, inclusive as ações que rodaram antes de uma falha. Hoje isso cobre as ações imediatas. Trabalhos longos, como importar pela IA, ficam para a tarefa que os trouxer.
10. **Desfazer pelo chat** só vale enquanto o pedido for o último passo da pessoa. Passos automáticos do app não contam. Se o desfazer fosse pular o passo do pedido e alcançar uma edição anterior da pessoa, o chat recusa e explica.
11. **Trocar de projeto** descarta o pedido e encerra a sessão do agente. Cada projeto tem o próprio servidor MCP, com endereço e token novos, para que uma chamada atrasada nunca alcance o projeto seguinte.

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
- **Aplicar só a parte que coube:** o resultado não é o que ela pediu ou aprovou.
- **Parar a Sala durante o pedido:** músicas prontas deixariam de entrar, e poderia haver silêncio.
- **Manter `play_song` em dois passos:** o pedido deixaria de ser o último passo, e o botão de desfazê-lo não funcionaria.
- **Pôr o ciclo do pedido em `app/`:** só daria para testar com a janela aberta.
- **Manter um servidor MCP e trocar o projeto por trás dele:** uma chamada antiga poderia mudar o projeto novo.

## Consequências
- Conflito passa a significar, quase sempre, que a pessoa mexeu na mesma coisa.
- A edição da pessoa durante o pedido não se perde: ou os dois cabem, ou o pedido não entra.
- Com uma proposta aberta, músicas novas esperam no fim da fila até a pessoa responder.
- Um pedido grande pode ser recusado por causa de uma música só, e enviar de novo gasta cota.
- Ao trocar de projeto, o agente perde o contexto da conversa. As mensagens continuam na tela.
- `core/` continua sem conhecer `room/`: a Sala entrega a ele o ajuste do pedido e a lista de músicas que não podem mudar.
- Os conflitos causados pela Sala e o pulo no desfazer foram deduzidos do código, sem executar. A implementação começa por testes que os provem.
- A prévia da proposta precisa ser refeita quando a fila muda. O custo não foi medido.
- Só o ouvido confirma que uma mudança pedida perto de uma troca entra sem estalo nem salto.
- O código da #77 só começa depois do aceite deste registro.
