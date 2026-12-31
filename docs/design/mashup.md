# Mashup na Sala · especificação da fase 3B

## Decisões do dono do projeto em 27/12/2026 · RF-40

1. **B · Ondas.** A voz e a base ficam alinhadas no mesmo relógio, com os seletores junto às ondas e as sugestões abaixo. A seta à esquerda devolve a fila.
2. **Fim da fila com desfazer.** “Aceitar mashup” adiciona o trecho ouvido ao fim da fila e preserva os originais. O aviso “Mashup adicionado ao fim da fila.” oferece “Desfazer”. Um passo reverte a edição inteira, inclusive pelo chat. Desde 31/12/2026, ele entra sempre entre as duas músicas, e a base vai para depois da voz se não estiver ali ([ADR 0016](../adr/0016-musica-com-partes-separadas.md#mudança-de-31122026-todo-mashup-novo-liga-as-duas-músicas)). O protótipo ainda mostra o fim da fila.
3. **Só o motivo curto.** A sugestão explica a combinação em linguagem simples, como “A base deixa espaço para a voz.” A nota pode ordenar os pares internamente. A tela omite a porcentagem de afinidade e qualquer marcador de nota ausente. Download e separação mantêm o progresso em porcentagem.

A proposta A · Lista foi descartada porque editar o par dentro da linha deixava menos espaço para relacionar cada música à sua onda, sobretudo em janela estreita.

## Como experimentar

[Abra o protótipo](mashup.html) diretamente no navegador dentro do repositório. Ele usa os [estilos da Sala](../../ui/room/room.css) e os [tokens](tokens.css). O seletor superior reinicia a demonstração na cena escolhida.

Em **Sala · Primeiro uso**, clique em **Mashup** ao lado de adicionar músicas e acione a prévia para ver a primeira separação. Em **Mashup · Sugestões**, as partes já estão prontas. O app sugere os pares sem IA. Escolha uma sugestão, troque a voz ou a base nos seletores ou use “Inverter voz e base”. A seta de desfazer local reverte a troca no rascunho. A prévia de 24 s pode ser pausada ou reposicionada.

A demonstração usa músicas inventadas e ondas desenhadas. O relógio avança sem áudio. O download e a separação são simulações aceleradas. O exemplo mantém um mashup e uma transição por vez. Os demais controles da Sala dão contexto visual.

## Estados compartilhados

| Quando | O que a pessoa vê e pode fazer |
| --- | --- |
| Primeira separação | “Separar as músicas?” e “O modelo que separa voz e instrumentos é só para uso pessoal e de pesquisa.” Foco em “Recusar”. Esc fecha. “Aceitar e baixar (84 MB)” inicia o download uma vez, conforme o [ADR 0015](../adr/0015-stems-com-demucs.md). Recusar mantém a Sala e mostra “Nada foi baixado.” |
| Preparo | “Baixando o modelo · 84 MB” e depois “Separando as músicas”, nomes, progresso e “Menos de 1 min por música.” A fila, a pausa da Sala e o chat continuam disponíveis. “Cancelar” interrompe o trabalho. |
| Fim | “Prévia pronta” e “Ouvir prévia · 24 s”, ou “Partes prontas” e “Voltar à transição”. Sem reprodução automática. |
| Erro ou interrupção | “Não foi possível separar as músicas.” ou “Separação cancelada”. “Tentar de novo” conserva o par. O X dispensa o aviso. |
| Transição · RF-20 | O quinto ícone abre “Troca por stems”. A linha tracejada sai e a cheia entra. Entra a bateria, depois o baixo e por último a voz. A música anterior sai na ordem inversa. A 120 BPM, 8 e 16 s representam 16 e 32 batidas. A cena “Sem tempo” mostra “As partes não ficaram prontas. A Sala vai usar a troca de graves sem parar o som.” Aplicar registra a alternativa no exemplo. |
| Assistente IA · RF-29 | Digite `@voz` ou `@instrumental` e parte do nome. ↑ e ↓ escolhem, Enter cita, Esc sai da busca. “Voz de Luz de Baunilha” e “Base de Cais de Vidro” podem ser removidas pelo X. No app, vincular o UUID da mídia e a parte, manter o áudio local e avisar se a origem sumir. A demonstração termina antes de enviar. |

## Interação e acessibilidade

Para implementar, seguir o [ADR 0011](../adr/0011-shadcn-ui-nas-telas-novas.md) com os componentes de diálogo, seleção e dica de shadcn/ui. O desenho usa HTML nativo. Tab percorre controles, setas mudam tipo e duração, Enter ou Espaço ativa botões e Ctrl+Z desfaz. Dicas aparecem no foco ou depois de 250 ms com o mouse. Foco amarelo de 2 px. Com movimento reduzido, as mudanças são imediatas.

Nas três superfícies, o menor contraste calculado do texto secundário é 7,26:1, da borda de controle 4,81:1 e do foco 10,65:1. A ação preenchida chega a 10,99:1. Ver [contraste da Sala](componentes.md#contraste-da-sala). Em janelas estreitas, os seletores e as sugestões quebram em linhas, com rolagem vertical.
