# Transição na Sala · RF-42

**Aprovada pelo dono do projeto em 29/12/2026.** [Abrir o editor](transicao.html) pelo arquivo, sem servidor. A [tabela de engenharia](../engenharia.md#análise-e-transições) é a única referência disponível. A primeira cena reúne os oito valores da tabela. Os nomes em português, os outros valores, as combinações de cada predefinição e os limites da demonstração são propostas nossas. Não sabemos o que “Rise” ou “Blend” fazem no outro app.

## Experimente com Maré e Lume

1. **Ouvir** inicia a passagem a 120 batidas por minuto. A linha amarela acompanha os pulsos. Parar, alterar uma opção ou chegar ao fim volta ao início. A janela clara entre as duas marcas azuis é o trecho em comum. Há um compasso de contexto de cada lado.
2. Em **EQ**, escolha **Perto do fim**. A linha tracejada desce em A e sobe em B a três quartos do caminho. A linha contínua indica volume e a pontilhada mostra quanto o filtro já deixou passar. Quanto mais alto o traço, mais se ouve daquela parte. Sem troca ou sem filtro, o respectivo traço some.
3. Ligue **Loop**. Nos últimos quatro compassos, A repete os quatro primeiros da passagem. Mude para **4 compassos**. Não cabe uma segunda vez. A repetição desliga, a linha explica o motivo e continua acessível por Tab. Voltar a oito libera a escolha.
4. **Troca suave** ou **Entrada direta** substitui todos os ajustes. Editar uma parte mantém as demais que cabem. A combinação sem nome aparece como **Personalizada**. Voltar aos valores iniciais desativa Salvar.
5. **Fechar** ou Esc descarta. **Salvar** guarda apenas nesta página até recarregar. Reabra pela linha do par para conferir. Tab e Shift+Tab percorrem os controles, setas mudam a seleção, Enter ou Espaço aciona os botões.

As músicas são fictícias. As ondas ilustram os ataques, sem medir áudio. A prévia usa pulsos gerados no navegador, dois timbres e um som grave. Simula o filtro pelo nível dos pulsos e o desalinhamento pelo intervalo entre eles. Serve para comparar gestos. A qualidade da passagem precisa de escuta no motor.

## Para o app

Abrir na fila, no espaço do editor atual. A cena mostra só esse trecho, sem sugestão e sem ordem automática. Manter os casos de sugestão, espera da fila, corte, subida e mashup dos [componentes da Sala](componentes.md#escolha-manual-e-memória--rf-33-e-rf-39). Usar os componentes do ADR 0011. Ao abrir, focar Predefinição. Ao sair, devolver o foco à transição. A Sala fornece os limites e o motivo de cada bloqueio. Se o par mudar, interromper a prévia, avisar e impedir salvar no par errado. Ver [ADR 0017](../adr/0017-transicao-por-partes.md).

Em até 800 px, usar uma coluna e rolagem vertical. Em até 380 px, pôr a escolha sob o rótulo. O leitor de tela recebe um resumo do desenho. O relógio não anuncia cada segundo. Sem animações de decoração. O cursor só anda durante a prévia solicitada.

Nos [tokens](tokens.css), sobre a superfície elevada, os contrastes de volume, graves e filtro são 7,52, 7,22 e 6,19 para 1. Texto secundário, bordas e foco chegam a 7,26, 4,81 e 10,65 para 1. As formas dos traços e as descrições repetem a informação de cor. As ondas de fundo são ilustrativas.
