# 0013. Onde guardar a transição que a pessoa escolheu

- Estado: Proposta
- Data: 2026-12-25

Completa os ADRs [0009](0009-transicao-entre-musicas.md) (como a transição soa e é gravada) e [0010](0010-fila-da-sala.md) (onde vive a fila), que continuam valendo.

## Perguntas para o dono do projeto

O estado só passa para Aceita depois das duas respostas. O texto abaixo supõe a opção (a) nas duas.

| Pergunta | Opções |
| --- | --- |
| 1. Você escolheu a transição de A para B, e outra música entrou no meio. O que acontece com a escolha? | **(a) Fica guardada para esse par e volta se A e B se juntarem de novo (recomendada)**; (b) segue a música que entra: vale para B, venha ela depois de quem vier; (c) some |
| 2. Escolher uma transição prende as duas músicas na ordem automática? | **(a) Sim: a ordem automática não separa as duas (recomendada)**; (b) não: ela pode separá-las, e a escolha deixa de valer enquanto estiverem longe |

- **Por que (a) na 1:** a transição foi escolhida ouvindo aquelas duas músicas. Em (b), ela pode não caber ou soar mal com outra. Em (c), mover uma música por engano apaga a escolha, e trazê-la de volta à mão não a recupera.
- **Por que (a) na 2:** em (b), o app poderia anular sozinho algo que a pessoa acabou de escolher.

## Contexto

A tela do editor (`ui/room/Editor.tsx`, `Queue.tsx` e `rules.ts`) e a conta (`mix/TransitionBuild` e `mix/TransitionChoices`) já existem. Falta guardar no projeto o que a pessoa, ou a IA a pedido dela, escolheu (#29, parte T1, e #75, PR E).

Hoje a Sala remonta as próximas trocas sempre que a fila muda ou uma análise termina, e usa a melhor opção segundo o app. Sem um lugar para a escolha, a primeira remontagem a apagaria.

A ficha da transição (`transitions`, do ADR 0009) não serve como fonte. Ela diz o que está montado, e não o que foi pedido:

- some quando as duas músicas deixam de ser vizinhas (`room/Timeline.cpp:381-385`);
- muda para a troca de 3 segundos quando o arquivo na nova velocidade não fica pronto a tempo;
- só existe entre músicas já montadas, e a fila pode ter músicas além das 10 montadas à frente.

## Decisão

**A escolha fica na entrada da fila da música que entra.** `QueueEntry` ganha um campo opcional, `chosenTransition`, com três valores, todos obrigatórios quando ele existe:

| Campo | O que guarda |
| --- | --- |
| `type` | `cut`, `fade`, `crossfade` ou `bassSwap`, como na ficha |
| `beats` | Quantas batidas da música que sai as duas soam juntas, como em `TransitionWish`; 0 no `cut` |
| `previousEntryId` | O `id` da entrada da fila que vem antes, para a qual a escolha foi feita |

```json
"queue": [
  { "id": "qa", "fileName": "a.wav", "fixed": false },
  { "id": "qb", "fileName": "b.wav", "fixed": false,
    "chosenTransition": { "type": "bassSwap", "beats": 32, "previousEntryId": "qa" } }
]
```

Ids encurtados, e `mediaId` e `clipId` omitidos.

**Por que o UUID da entrada anterior.** Um índice muda quando algo é movido ou tirado, e a regra 5 do [AGENTS.md](../../AGENTS.md) o proíbe. O `mediaId` não distingue os lugares quando a mesma música está duas vezes na fila, e pode ainda não existir. O `id` da entrada nasce com ela e não muda.

**Quando vale.** A escolha só é usada se a entrada logo antes for a de `previousEntryId`. Senão, a troca é a automática, e a escolha espera guardada.

- Cada entrada guarda uma escolha só. Escolher a troca de X para B substitui a que B tinha com A.
- Tirar A da fila apaga a escolha de B no mesmo passo, para não sobrar um `id` que não existe. Desfazer traz as duas coisas de volta.
- Se a escolha não couber mais, porque a análise mudou, por exemplo, ou se o arquivo não ficar pronto a tempo, toca a troca que o app já usaria nesse caso. A escolha continua guardada.
- Sem o campo, tudo funciona como hoje.

**Quem muda é um comando próprio**, pelo barramento, que cria, troca ou apaga a escolha. Ele valida o tipo, as batidas e se as duas entradas existem e são vizinhas. Se a duração cabe entre as duas músicas é a Sala que confere, porque `core/` não conhece as análises.

### Como se liga ao resto

Decisões técnicas do orquestrador:

1. **O motor guarda o editor aberto** e calcula as opções só para aquele par. A transição atual vai à tela com o mesmo número de batidas da opção correspondente, e não com um valor arredondado. Assim, aplicar sem mudar nada não cria um passo de desfazer vazio.
2. **“Próxima” com dois cliques ignora a escolha** e mantém a troca curta do ADR 0009. Quem pede a próxima quer que ela entre logo, e a escolha foi feita para o fim da música.
3. **`set_transition`, a ferramenta da IA, confere duas vezes.** A Sala confere as opções na chamada, para a IA saber na hora, e de novo ao aplicar o rascunho. Se não couber mais, o pedido inteiro é recusado, e nada entra pela metade.
4. **`room/Timeline` passa a diferenciar dois casos que hoje confunde:**
   - **Crossfade no ritmo e troca de 3 segundos.** Os dois têm o tipo `crossfade`, e hoje só `bassSwap` e `fade` contam como troca no ritmo. O crossfade escolhido precisa contar também.
   - **Corte seco.** Ele não depende do arquivo na nova velocidade, então continua sendo corte mesmo sem esse arquivo pronto. Ganha um fade de 5 ms contra estalo, como o corte de “Próxima” com um clique já tem.

## Alternativas

| Alternativa | Por que não |
| --- | --- |
| Usar a ficha da transição | Some quando o par se separa e diz o que toca, não o que foi pedido. Mantê-la sem o par a faria descrever uma troca que não existe |
| Um mapa separado, com uma escolha por par | Guardaria várias escolhas para a mesma música, mas seria mais uma lista para limpar, comparar e sincronizar com a fila. O ganho só aparece se a pessoa alternar entre pares já escolhidos |
| Índice da música anterior na fila | Passa a apontar para outra música quando a fila muda, e quebra a regra 5 |
| `mediaId` da música anterior | Confunde os dois lugares de uma música repetida e não existe antes de o arquivo ser lido |
| Guardar na música que sai | Funciona igual, mas a tela e a ação `applyTransition` já identificam a troca pela música que entra |

## Consequências

- **Formato salvo:** o campo é opcional e `formatVersion` continua 1. Um projeto antigo abre sem migração e com o comportamento automático de hoje. Já uma versão antiga do app recusa um projeto que tenha o campo, como aconteceu com os campos do ADR 0009.
- **Desfazer:** a escolha e a remontagem da mixagem vão no mesmo grupo, então um desfazer volta as duas.
- **Troca que já começou:** vale o limite do ADR 0009. Perto demais da troca, a edição é recusada com o motivo.
- **Conflito com a IA:** a escolha faz parte da entrada da fila. Se a pessoa mudar a transição de uma música que o pedido da IA também muda, conta como conflito. As regras com a música tocando estão no ADR 0012, ainda em proposta no PR #292.
- **Ordem automática:** com (a) na pergunta 2, cada escolha deixa menos liberdade para o app ordenar a fila.
- **Se as respostas mudarem:** (b) na pergunta 1 dispensa `previousEntryId`; (c) pede apagar a escolha em toda edição que separe o par. A pergunta 2 não muda o campo.
- **Só dá para conferir ouvindo:** se o corte seco com 5 ms sai sem estalo em músicas de verdade.

## Divisão em pull requests

| PR | Entrega | Espera por |
| --- | --- | --- |
| T1 | O campo na fila: modelo, comando, contrato do projeto e salvamento | Aceite deste registro |
| T2 | A Sala monta a escolha (`room/Changes` e `room/Timeline`), com o crossfade no ritmo e o corte seco | T1 e #300 |
| T3 | Ação, opções, estado do editor, desfazer e recusas em `room/Room` | T2 |
| T4 | Contrato da Sala, `ui/room/connection.ts` e autoteste | T3 |
| T5 | Ferramenta `set_transition` (#75, PR E) | T4 |
| T6 | Sugestão no editor (#73, PR 4) | T4 e os PRs 2 e 3 da #73 |

**Não verificado:** este registro saiu da leitura do código, sem executar nada. T1 e T2 começam por testes de salvar e reabrir, separar e juntar o par, música repetida e desfazer.
