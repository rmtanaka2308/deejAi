# 0017. Como guardar a transição por partes

- Estado: Aceita
- Data: 2026-12-29

## Contexto

A [Sala](../engenharia.md#análise-e-transições) precisa lembrar, por exemplo, que B entra de uma vez e só recebe os graves no meio. O [editor atual](../../ui/room/Editor.tsx) pede tipo e duração. Hoje escolher a troca de graves também escolhe como o volume sobe. RF-42 separa essas decisões. A edição precisa funcionar sem IA (RF-39), sobreviver à remontagem (ADR 0013) e permitir desfazer (RF-07).

### Respostas do dono do projeto

Em 29/12/2026, o dono do projeto aprovou o desenho, aceitou este registro e ficou com a recomendação nas quatro perguntas.

| Pergunta | Recomendação (escolhida) | Outra opção e custo |
| --- | --- | --- |
| Como editar na fila? | [Duas ondas e oito escolhas visíveis](../design/transicao.md), com uma coluna na janela estreita. Permite comparar os valores. | Abrir uma parte por vez economiza altura, mas esconde as demais. |
| O que “Automática” faz ao salvar? | Preenche o editor e fixa os valores ouvidos para o par quando houver mudança. Oferecer “Voltar à escolha da Sala” separadamente para apagar a escolha. | Apagar a escolha ao salvar Automática permite novas sugestões, mas o som pode mudar na próxima análise. |
| O que guardar? | Valores explícitos no par, com a montagem efetiva registrada à parte. Permite reabrir mesmo se o catálogo mudar. | Nome da predefinição e diferenças ocupam menos, mas exigem manter todas as versões do catálogo. |
| Por onde começar? | Mostrar ondas e editar a duração das trocas atuais. Depois ouvir antes de salvar. | Começar pela audição exige primeiro resolver como ouvir com a Sala tocando. |

## Decisão

Manter a separação dos ADRs [0009](0009-transicao-entre-musicas.md), [0010](0010-fila-da-sala.md) e [0013](0013-escolha-de-transicao.md). Há três perguntas diferentes.

1. **O que a pessoa pediu?** Em `projeto.json`, na entrada B de `queue`, estender `chosenTransition` com um objeto opcional `parts`. O par é o UUID da entrada anterior A e o UUID da entrada B, mesmo com mídias repetidas. Exemplo proposto para a cena inicial do [protótipo](../design/transicao.html), dentro de B.

```json
{
  "chosenTransition": {
    "previousEntryId": "381d24b3-8c6c-413e-937a-ae05db22650a",
    "type": "bassSwap",
    "beats": 32,
    "parts": {
      "volume": "instantInFadeOut",
      "bass": "middle",
      "filter": "openByMiddle",
      "effect": "none",
      "loop": "none",
      "align": true
    }
  }
}
```

2. **O que foi montado?** Em `transitions`, manter UUID, `fromClipId`, `toClipId`, tipo e `lengthBeats` efetivos. Acrescentar `parts` opcional com os valores efetivamente usados em uma montagem personalizada. Permite identificar o desenho anterior ao remover uma passagem, mesmo se a escolha já mudou. Se o preparo atrasar e entrar a troca curta comum, a ficha diz `crossfade`, com a duração real e sem partes. A escolha acima permanece. Desmontar remove a ficha. Nunca deduzir a escolha dela.
3. **O que produz o som?** Continuam valendo os clipes, velocidades, fades, efeitos e curvas montados. O motor ignora a ficha ([ProjectModel.h](../../core/ProjectModel.h)). Para repetição, propor uma receita opcional no clipe que sai, com início e extensão na origem em amostras, destino em batidas e número de repetições. Preparar arquivo derivado antes de tocar, com a mesma duração e emendas suaves. Reconstruir sem cache a partir da mídia e da receita, inclusive se a fila mudar. Segue a estratégia dos ADRs [0004](0004-time-stretch-pre-renderizado.md) e [0016](0016-musica-com-partes-separadas.md). Não criar entradas extras nem confundir loop com mashup.

### Regras de leitura e escrita

- A predefinição preenche os valores. Seu nome é deduzido na tela. “Personalizada” significa que nenhum conjunto coincide. A duração continua em `beats` da música que sai. Compassos em 4/4 e segundos são apresentação. Guardar pontos na linha do tempo em batidas, ganhos em dB e frequências em Hz.
- Com `parts`, exigir os seis campos. Proposta inicial de vocabulário fechado na ordem do exemplo — `gradual` ou `instantInFadeOut`, `none/middle/late`, `none/openByMiddle/openByEnd`, `none/shortEcho`, `none/repeatFirst16` e booleano. `late` troca aos 75%. A repetição exige 32 batidas. Cada entrega habilita somente opções reproduzíveis. Derivar e validar o tipo de base — `bassSwap` para troca de graves, `crossfade` para as demais sobreposições personalizadas. Recusar combinações contraditórias. Corte e Subida mantêm a receita atual sem partes. Para desligar o alinhamento, exigir um plano validado sem ajuste de velocidade. Batida incerta continua limitada à alternativa curta ou corte.
- Se o resultado inteiro coincidir com uma receita antiga, usar a representação antiga. Não igualar só por tipo e duração. Ao abrir sem `parts`, seguir exatamente a montagem anterior, inclusive volumes próprios de cada tipo, sem recalcular pela predefinição da tela. Sem escolha, segue a automática. Não regravar ao abrir. Estender modelo, comparação, [contrato v1](../../contract/v1.schema.json), leitura, escrita e recuperação juntos. Manter `formatVersion` 1 como no ADR 0013. Leitores antigos estritos recusam arquivos com campos novos. Avisar antes da primeira gravação incompatível. Rejeitar valores desconhecidos ou incompletos com motivo.
- Uma escolha por B. Separar manualmente o par suspende a escolha até o reencontro. A ordem automática preserva o par junto. Escolher X → B substitui A → B. Excluir A limpa a referência no mesmo passo. Uma escolha que deixou de caber fica guardada, com aviso da alternativa usada. “Próxima” antecipada mantém a regra do ADR 0013.

### Edição, audição e IA

A interface do [ADR 0002](0002-react-no-webview.md) recebe da Sala as opções válidas e o motivo das recusas. Editar só muda o rascunho. Ouvir prepara uma cópia isolada com o mesmo montador. Proponho pausar a Sala durante a prévia e retomar do ponto anterior apenas se ela tocava e não houve outra ação de transporte. Parar, fechar ou trocar de par descarta a prévia. Sem posição, cache ou rascunho no projeto.

Salvar confere novamente vizinhança, escolha de origem, análise, preparo e limite de reprodução. O núcleo valida UUIDs, enumerações, números finitos, intervalos e coerência. A Sala valida o que cabe. Um grupo no barramento reúne [SetChosenTransitionCommand e SetTransitionInfoCommand](../../core/Commands.h), remoções, ajustes de clipes, efeitos, automações e remontagem seguinte. Falha cancela tudo. Desfazer e refazer abrangem o grupo inteiro. Sem diferença, nenhum passo. Preservar o que tocou e a janela protegida de 2 s do ADR 0009. Recusar e explicar se a edição a atingir. Parar libera o histórico.

Estender [set_transition](../../mcp/RoomTools.cpp) com as mesmas partes opcionais e expor valores atuais e opções na leitura. Uma chamada antiga continua válida para receitas antigas. Se já houver partes personalizadas, exigir a receita completa ou confirmação explícita de substituição para não as perder. Validar ao pedir e ao aplicar. Retornar antes, depois, motivo de recusa, alternativas e `soundChanges` considerando também as partes.

Comparar a escolha inteira e o par de origem em [Room.cpp](../../room/Room.cpp). Se a pessoa salvou outro volume enquanto a IA mudava o filtro do mesmo par, recusar o pedido em conflito, liberar a fila e oferecer reenviar pelo chat. Evitar combinar duas versões que ninguém ouviu. Se a IA aplicou primeiro, bloquear o Salvar desatualizado e oferecer recarregar. Remontar só o clipe com a mesma mídia não gera conflito por si. Manter as exceções e a confirmação para o restante aplicável do [ADR 0012](0012-pedido-da-ia-com-musica-tocando.md).

## Consequências para o som

Leitura do código de `c07fd592`. Os nomes das opções e os limites novos são propostas. A prévia em HTML usa sons sintéticos e não comprova o comportamento do motor.

| Parte | O que já existe | O que falta |
| --- | --- | --- |
| Predefinição | [TransitionChoices.cpp](../../mix/TransitionChoices.cpp) escolhe entre corte, Subida, troca suave e troca de graves. [TransitionBuild.h](../../mix/TransitionBuild.h) recebe tipo e batidas. | Expandir uma escolha em valores editáveis e levar a receita até a montagem. |
| Duração | [TransitionChoices.h](../../mix/TransitionChoices.h) oferece 8, 16 ou 32 batidas alinhadas, 2, 4 ou 8 compartilhadas na Subida e troca curta de 3 s sem grade. Corte tem zero. | Mostrar só o que cabe, com segundos reais e compassos quando aplicáveis. Revalidar as partes a cada mudança. |
| Volume | [TransitionBuild.cpp](../../mix/TransitionBuild.cpp) monta fades de clipe na troca suave, metades na de graves e curvas na Subida. | Desacoplar a entrada imediata de B da saída gradual de A, suavizar o ataque contra estalo e conferir o nível somado. |
| EQ | [Transition.h](../../mix/Transition.h) planeja a troca. [TransitionBuild.cpp](../../mix/TransitionBuild.cpp) cria o EQ de graves e [Equalizer.cpp](../../audio/Equalizer.cpp) processa o ganho. | Escolher o instante sem mudar o volume. Reconhecer e retirar só os pontos gerados ao remontar. |
| Filtro | [ProjectModel.cpp](../../core/ProjectModel.cpp) lista `highpass`, mas [PlaybackGain.h](../../audio/PlaybackGain.h) lê os EQs e [Equalizer.cpp](../../audio/Equalizer.cpp) seleciona `eq3`. | Implementar passa-alta com frequência de corte variável, que deixa os graves voltarem em B. Definir a curva, suavizar e testar reprodução e exportação. |
| Efeitos | O mesmo [catálogo](../../core/ProjectModel.cpp) descreve `delay`. A [publicação de efeitos](../../audio/PlaybackGain.h) não toca esse eco. | Eco curto de A com início, fim, memória preparada e limite para a cauda. Evitar que vaze na próxima troca. |
| Loop | [PlaybackEngine.cpp](../../audio/PlaybackEngine.cpp) desliga a repetição do clipe. | Preparar e refazer o trecho repetido, testar emendas, cache e pontas da passagem. |
| Alinhar batidas | [Transition.cpp](../../mix/Transition.cpp) calcula velocidades e erro entre batidas. [TransitionChoices.cpp](../../mix/TransitionChoices.cpp) já prevê a troca curta sem alinhamento. | Permitir desligar em par compatível, recalcular as entradas seguintes e as opções. Não forçar alinhamento fora dos limites de confiança, 6% e 35 ms. |

Preparar tudo fora da thread de áudio. Entregar cópias imutáveis por estruturas sem trava e liberar as anteriores em outra thread. Sem alocação, E/S, chamadas de sistema, logs ou acesso ao modelo durante o processamento. Conferir em [Timeline.cpp](../../room/Timeline.cpp) também as decisões que hoje inferem alinhamento e curvas só pelo tipo.

## Alternativas

- **Só a ficha e as curvas** economizam dados. Perdem a intenção quando o par sai da janela montada ou toca uma alternativa.
- **Mapa por dois UUIDs** lembra várias combinações para B. Exige limpar referências e muda a regra de uma escolha por entrada.
- **Escolha completa e ficha mínima** reduzem duplicação. Depois de uma alternativa ou mudança na fila, fica difícil saber quais curvas foram geradas e quais a pessoa editou. Recomendo a ficha efetiva com partes e testes contra divergência.

## Entregas pequenas e aceite

| Ordem | Entrega útil | Aceite |
| --- | --- | --- |
| 1 | Ondas, grade e duração no editor de tipos atual, sem mudar o formato | Com dois arquivos gerados, mudar 16 para 32 batidas desloca os limites e atualiza os segundos. Fechar preserva 16. Salvar, desfazer e refazer dão 32, 16 e 32. Testar teclado e largura estreita. |
| 2 | Ouvir e parar o rascunho dos tipos atuais, sem mudar o formato | Ouvir uma duração diferente sem alterar fila, arquivo ou histórico. Parar devolve o transporte. Conferir começo e fim contra renderização. |
| 3 | Primeira parte independente, entrada direta de B, com extensão do formato | Mesmo tipo e duração, volume diferente. Reabrir, separar e reunir, testar alternativa curta e recuperação. Projeto antigo soa igual. Impedir sobrescrita pelo chat antigo. |
| 4 | Troca de graves tardia | Renderizar tons gerados e medir a troca aos 75% sem mover o volume. Remontar sem deixar pontos duplicados. |
| 5 | Editar partes pelo chat | Alterar só EQ preserva volume. Edição simultânea do mesmo par recusa o pedido. Par independente continua editável. |
| 6 | Desligar alinhamento | Comparar pulsos com e sem ajuste. Recusar batida incerta e preservar a próxima entrada. |
| 7 | Filtro na entrada | Medir atenuação do grave no início e retorno no meio ou no fim, também na exportação. |
| 8 | Eco curto | Impulso gera repetição só na saída escolhida. Parar e recomeçar não reaproveita cauda. |
| 9 | Repetir quatro compassos | Segunda metade repete a primeira sem aumentar duração. Recusar trecho curto com motivo. Reabrir sem cache dá o mesmo resultado. |

Em cada edição, testar aplicar, desfazer, refazer e rejeição sem efeito parcial. Para áudio, definir tolerâncias no teste antes do código. O dono confere por escuta ataques, volume, emendas e caudas. Nenhuma dessas entregas de implementação faz parte da #567.
