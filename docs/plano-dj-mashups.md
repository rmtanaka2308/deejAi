# Mashups na Sala e DJ automático

Plano de 29/12/2026 ligado à [fase 3B](plano-fase-3b.md) e à [issue #149](https://github.com/rmtanaka2308/deejAi/issues/149).
Os critérios abaixo orientam a implementação. As ampliações propostas dependem das decisões de produto, arquitetura e privacidade indicadas ao fim. Continuam valendo [engenharia](engenharia.md) e o [ADR 0016](adr/0016-musica-com-partes-separadas.md).

## P0 · Uma passagem de X para Y, uma única vez

**Relato para reproduzir (RF-07, RF-40).** Com X tocando e Y em seguida, a pessoa pediu um mashup entre elas. Não viu o ícone, encontrou um cartão no fim, colocou esse cartão como próximo e ouviu dois mashups seguidos. Verificar separadamente o estado exibido, as entradas da fila e o áudio programado antes de atribuir uma causa.

1. Registrar no teste os UUIDs das duas entradas e do trabalho. Verificar pedido, separação, renderização, inserção e reprodução. Repetir com clique duplo, novo pedido pelo chat e mudança de ordem durante o preparo.
2. Ao aceitar o pedido, mostrar **Preparando** junto à passagem em **A seguir** ou na fila. Exibir progresso real e permitir cancelar. Ao concluir, mostrar **Pronto** e permitir remover. Durante a reprodução, indicar **Tocando**. Em caso de erro, limpar o progresso e explicar o ocorrido. Usar texto acessível além do ícone.
3. Tratar todo mashup novo como ponte entre a voz e a base (decisão do dono do projeto em 31/12/2026, no [ADR 0016](adr/0016-musica-com-partes-separadas.md#mudança-de-31122026-todo-mashup-novo-liga-as-duas-músicas)). Se as duas não são vizinhas, levar a base para logo depois da voz, com desfazer. Revalidar o par e o tempo disponível ao concluir. Se o encaixe se perder, avisar e preservar a fila, sem transformar a ponte em faixa no fim. Os mashups avulsos já salvos continuam tocando como estão.
4. Proteger contra repetição acidental do mesmo par no pedido e ao mover para a próxima posição. Preservar escolhas intencionais envolvendo outras duplas e ocorrências distintas das mesmas músicas.

**Aceite.** No caso relatado, ouvir X, uma única passagem e Y. Conferir que não sobra cartão no fim. Se a ponte chegar tarde, a troca normal continua. Testar também cancelar, remover, desfazer, refazer, salvar e reabrir. Uma troca de ordem durante o preparo nunca deve associar o indicador a outra música.

## P0 · Escolher a entrada e a saída pelo que se ouve

**RF-16, RF-20, RF-21 e RF-40.** As emendas atuais de 5 ms protegem contra estalos. Antes de mudar a duração, renderizar a sequência completa com sinais gerados e localizar saltos de volume, interrupções de frase e sobreposição de graves ou vozes.

1. Analisar as duas extremidades em conjunto. Comparar nível, energia por banda, batidas fortes, frases, presença vocal e mudanças de instrumentação nos trechos adjacentes. Avaliar a confiança da grade e o espaço disponível.
2. Escolher uma técnica por lado. Preservar um corte de impacto quando coincidir com a intenção musical. Experimentar mistura gradual, troca de graves e entrada ou retirada por camadas em janelas de 1, 2, 4, 8 ou 16 batidas. Ajustar ouvindo.
3. Na entrada, manter a voz de X contínua enquanto entra a base de Y. Na saída, retirar a voz de X e recuperar os elementos de Y no ponto em que a base chegou. Evitar dobrar a mesma base durante a sobreposição. Se faltar espaço ou confiança, usar uma passagem segura já suportada.

**Aceite.** Renderizar entrada suave com saída suave, corte com saída suave e o inverso. Testar andamentos diferentes, ausência de voz, graves fortes e trechos curtos. Marcar batidas conhecidas para detectar repetição ou salto. Justificar tolerâncias no teste. Ouvir as duas emendas no contexto do set antes de escolher os parâmetros finais.

## P1 · Atalhos para escolher a dupla

**RF-40.** Tanto em Voz quanto em Base, oferecer **Tocando agora** e **Próxima**, com o nome da música e indicação da escolha. Retirar essas músicas das listas suspensas. Manter a inversão e a seleção manual. Desabilitar fontes ausentes, já usadas no outro campo ou que sejam mashups.

**Aceite.** Escolher X e Y em dois cliques ou pelo teclado. Cobrir fila vazia, somente duas músicas, mudança de faixa com o painel aberto e uma ponte já pronta antes de Y. Atualizar atalhos sem substituir escolhas manuais silenciosamente.

## P1 · Terminar no verso escolhido

**RF-40.** Na letra sincronizada, a pessoa escolhe a linha em que a voz termina, e pode pedir um mashup curto. O pedido leva `voiceEndSeconds` e `short` ([contrato](../contract/README.md#mashup)). O fim cai naquele ponto ou no compasso anterior, e o mashup dura pelo menos 20 s. Sem escolha, o app decide como antes.

**Aceite.** Ouvir a voz parar no verso escolhido e a base seguir sozinha dali. Um ponto que não deixa 20 s é recusado com o motivo, sem mexer na fila. Tentar de novo mantém a escolha.

## P1 · Descobrir primeiro e preparar em lotes

**RF-10, RF-31 e RF-40.** Avaliar todas as vizinhas futuras elegíveis com a análise local. Separar a cobertura da fila do limite de quatro sugestões visíveis. Registrar por par o motivo de aceitação, rejeição ou análise pendente. Reservar a separação de instrumentos para as melhores candidatas.

Planejar a distribuição pelo set considerando qualidade, distância entre mashups e prazo de preparo. Executar até três pedidos por rodada, respeitando a capacidade real de processamento. Revalidar após cada conclusão, falha ou edição. Manter o que continua válido e avançar sem insistir em pares rejeitados. Respeitar aleatório e passagens protegidas. O DJ pode rever escolhas manuais em uma nova rodada. Uma edição feita depois do anúncio do plano tem prioridade sobre o preparo pendente.

**Aceite.** Com 50 músicas e várias boas duplas no começo, avaliar também 49 e 50. Verificar que uma boa dupla no fim pode ser preparada e que o processo termina mesmo após cancelamentos ou falhas. Não exigir um mashup para cada música.

Na primeira versão (#605), o DJ automático divide as passagens que ainda vão tocar em até três partes e pode pedir uma dupla de cada parte. Quando ele pede pelo menos um mashup, o app prepara um por vez e escolhe os próximos lotes localmente, sem gastar outra chamada de IA. Nos lotes seguintes, reserva de duas a cinco posições entre os inícios dos mashups, conforme o tamanho da fila restante. Cancelar pula a dupla atual. Desligar o DJ automático interrompe os próximos pedidos e deixa terminar o preparo em andamento. A escolha manual continua disponível.

Desde a #609, o app anuncia todos os lotes antes de iniciar o preparo. O chat informa quantos mashups estão previstos e o painel do DJ mostra cada dupla e seu estado, mesmo com o chat fechado. Só as duplas anunciadas podem começar. O plano é uma previsão e não faz parte do projeto salvo.

## P1 · Compatibilidade de vibe

**RF-16, RF-31 e RF-40.** Começar com energia, dança, ritmo, densidade, timbre e presença vocal por trecho. Acrescentar humor, estilo, instrumentação e contexto com fonte e confiança. Admitir valores desconhecidos. Comparar também com as últimas músicas e com as próximas planejadas. Usar músicas intermediárias quando a intenção for mudar de clima aos poucos.

Após os filtros técnicos, experimentar 25% para vibe, 20% para ritmo, 15% para tom, 15% para energia, 15% para encaixe vocal e instrumental e 10% para contexto. Ajustar com escuta e evitar penalizar dados ausentes.

**Aceite.** Entre duplas de andamento e tom semelhantes, priorizar a que mantém o clima desejado. Testar mudança de estilo pedida explicitamente e informações incompletas.

## P2 · Pesquisa opcional, chat e planejamento contínuo

- **Pesquisa.** Propor consultas de até dez músicas por lote, com aviso e autorização prévia. Conferir artista, título e versão. Complementar gênero, época, produção, atmosfera, popularidade e contexto cultural. Guardar fonte, confiança e validade em cache. Nunca enviar áudio. Verificar funcionamento offline, cache válido e versões ambíguas. O cálculo das sugestões continua local.
- **Chat.** Comentar apenas mudanças importantes confirmadas, como um mashup especial ou uma mudança de energia, estilo ou ordem. Agrupar decisões relacionadas, respeitar conversas em andamento, permitir desligar e experimentar cinco minutos entre comentários espontâneos. Erros que exigem ação continuam visíveis. Testar sessão longa sem avisos de rotina, repetições ou anúncios de trabalhos que falharam.
- **Planejamento.** Reavaliar a parte futura afetada quando a fila, a reprodução, o pedido da pessoa ou os dados mudarem. Testar eventos simultâneos, encerramento do modo automático e preservação de edições manuais.

## Entrega e decisões em aberto

Cada alteração passa pelo barramento de comandos quando modifica o projeto. Manter análise e preparação fora da thread de áudio (RNF-02). Testar a área de cada entrega e registrar o que falta ouvir ou verificar. Atualizar a engenharia e, quando necessário, o ADR antes de alterar o comportamento documentado. Validar com o dono do projeto a mudança das emendas de 5 ms, as opções visuais, os parâmetros experimentais, a fonte de pesquisa, os dados enviados e qualquer nova dependência.
