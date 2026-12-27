# Mashup na Sala · proposta para a fase 3B

[Abra o protótipo](mashup.html) diretamente no navegador, dentro do repositório. Ele lê os [estilos da Sala](../../ui/room/room.css) e os [tokens](tokens.css). A barra superior é só da demonstração. Alterne A e B com o mesmo par ou reinicie pelo seletor de cenas.

Para experimentar o primeiro uso, escolha **Sala · Primeiro uso**, clique em **Mashup** ao lado de adicionar músicas e dê play na prévia. Para comparar as opções sem esperar, comece em **Mashup · Sugestões**. São músicas inventadas, ondas desenhadas e notas ilustrativas. O relógio avança sem áudio. O download e a separação são simulações aceleradas. Os demais controles da Sala dão contexto visual. Não há serviço de IA, arquivos de som ou dependências novas.

## Duas maneiras de escolher · RF-40

- **A · Lista.** A fila fica visível. Cada linha traz voz, base, motivo, afinidade e prévia. A seta abre os dois seletores na própria linha. Boa para comparar pares sem tirar os olhos da próxima música.
- **B · Ondas.** O espaço da fila vira uma mesa com voz e base alinhadas no mesmo relógio. As sugestões abaixo carregam um par na mesa. A seta à esquerda devolve a fila. Recomendo B para começar porque o nome de cada parte fica junto da onda correspondente, inclusive em janela estreita. O custo é um clique para voltar à fila.

“Voz de uma música sobre a base de outra” explica a ação. O app sugere os pares sem IA e dá um motivo curto, como “A base deixa espaço para a voz.” Troque uma música nos seletores ou use “Inverter voz e base”. Uma escolha manual sem nota mostra um traço. A prévia dura 24 s e pode ser pausada ou reposicionada. A seta de desfazer local reverte a troca no rascunho.

“Aceitar mashup” propõe adicionar o trecho ouvido ao fim da fila, preservando os originais. “Mashup adicionado ao fim da fila.” oferece “Desfazer”. A edição é uma só, inclusive pelo chat. O exemplo mantém um mashup e uma transição por vez.

## Estados compartilhados

| Quando | O que a pessoa vê e pode fazer |
| --- | --- |
| Primeira separação | “Separar as músicas?” e “O modelo que separa voz e instrumentos é só para uso pessoal e de pesquisa.” Foco em “Recusar”. Esc fecha. “Aceitar e baixar (84 MB)” inicia o download uma vez. Recusar mantém a Sala e mostra “Nada foi baixado.” |
| Preparo | “Baixando o modelo · 84 MB” e depois “Separando as músicas”, nomes, progresso e “Cerca de 2 min por música.” A fila, a pausa da Sala e o chat continuam disponíveis. “Cancelar” interrompe o trabalho. |
| Fim | “Prévia pronta” e “Ouvir prévia · 24 s”, ou “Partes prontas” e “Voltar à transição”. Sem reprodução automática. |
| Erro ou interrupção | “Não foi possível separar as músicas.” ou “Separação cancelada”. “Tentar de novo” conserva o par. O X dispensa o aviso. |
| Transição · RF-20 | O quinto ícone abre “Troca por stems”. A linha tracejada sai e a cheia entra. Entra a bateria, depois o baixo e por último a voz. A música anterior sai na ordem inversa. A 120 BPM, 8 e 16 s representam 16 e 32 batidas. A cena “Sem tempo” mostra “As partes não ficaram prontas. A Sala vai usar a troca de graves sem parar o som.” Aplicar registra a alternativa no exemplo. |
| Assistente IA · RF-29 | Digite `@voz` ou `@instrumental` e parte do nome. ↑ e ↓ escolhem, Enter cita, Esc sai da busca. “Voz de Luz de Baunilha” e “Base de Cais de Vidro” podem ser removidas pelo X. No app, vincular o UUID da mídia e a parte, manter o áudio local e avisar se a origem sumir. A demonstração termina antes de enviar. |

## Interação e decisões pendentes

Para implementar, seguir o [ADR 0011](../adr/0011-shadcn-ui-nas-telas-novas.md) com os componentes de diálogo, seleção e dica de shadcn/ui. O desenho usa HTML nativo. Tab percorre controles, setas mudam tipo e duração, Enter ou Espaço ativa botões e Ctrl+Z desfaz. Dicas aparecem no foco ou depois de 250 ms com o mouse. Foco amarelo de 2 px. Com movimento reduzido, as mudanças são imediatas.

Nas três superfícies, o menor contraste calculado do texto secundário é 7,26:1, da borda de controle 4,81:1 e do foco 10,65:1. A ação preenchida chega a 10,99:1. Ver [contraste da Sala](componentes.md#contraste-da-sala). Em janelas estreitas, os seletores e as sugestões quebram em linhas, com rolagem vertical.

O dono do projeto decide entre A e B, se aceitar coloca o trecho no fim da fila e se a nota aparece em porcentagem. A recomendação é manter o motivo visível e validar a escala da nota antes de exibir percentuais no app. O aviso de uso pessoal e de pesquisa segue a decisão de baixar o modelo sob demanda no ADR 0015. O destino dos demais instrumentos na troca fica para a definição da receita.
