# 0004. Time-stretch preparado por nós, antes de tocar

- Estado: Aceita
- Data: 2026-12-19

## Contexto
O deejAi emenda músicas com BPMs diferentes. O [ADR 0003](0003-tracktion-engine.md) manda rever a escolha do Tracktion se o time-stretch não aguentar as emendas. O [teste F1-14](../relatorios/f1-14-time-stretch.md) mostrou que o time-stretch de dentro do Tracktion não aguenta: as músicas ficam de 10 a 15 ms fora de sincronia, há até 110 ms de silêncio na volta do loop e, em tempo real com Signalsmith e 32 faixas, o áudio passa do prazo. O resto do motor passou.

## Decisão
1. Manter o Tracktion como motor. O time-stretch dele não é usado.
2. Esticar o áudio em segundo plano com o Signalsmith Stretch (MIT), que já vem no código do Tracktion que usamos. O Tracktion recebe o arquivo pronto e toca como áudio comum.
3. O arquivo esticado é cache: fica em `cache/`, pode ser apagado e refeito, e não entra no `projeto.json`.

## Alternativas
- **Corrigir o time-stretch do Tracktion:** são vários defeitos abertos, e o do tempo real exige mexer na base do motor.
- **Motor próprio sobre o JUCE:** continua como plano B. Custa refazer clipes, transporte, mixagem e efeitos para resolver um problema que esta proposta já resolve.
- **Rubber Band:** pode soar melhor, mas é dependência nova e não foi medido. A troca fica isolada na preparação do arquivo, então pode ser reavaliada na fase 3A.

## Consequências
- As batidas ficam a menos de 1 ms do lugar. Foi medido com projeto a 120 e 127,3 BPM, arquivo de 44,1 e 48 kHz, clipe que começa no meio do arquivo e músicas de 4 minutos, sempre com áudio sintético.
- O esticamento não cria buracos nem estalos a 120 BPM. Dois defeitos ficam pendentes:
  - **Estalo quando a reprodução salta** (volta do loop da região ou pulo). Acontece também sem esticar nada, porque é do transporte do Tracktion. Vale para qualquer opção que mantenha o Tracktion. Está na issue #57, para a F1-5.
  - **Queda de 1,25 ms na emenda de um trecho esticado em loop** quando as duas pontas do som não se encaixam, medida a 127,3 BPM com tom puro. É do nosso crossfade. Na fase 3A, a emenda deve ser escolhida no ponto em que as pontas mais se parecem. Ainda não foi construído.
- Mudar o BPM não é instantâneo: cerca de 4 s por música de 4 minutos, em um núcleo. A interface precisa mostrar o preparo e dizer o que se ouve enquanto isso.
- Cada música esticada ocupa cerca de 69 MB de cache por BPM, e o cache precisa de um limite.
- A preparação precisa trabalhar em blocos. A sonda, com tudo em memória, chegou a 561 MB por música, e um loop do tamanho de uma música inteira pediria cerca de 804 MB (calculado).
- Muitas faixas lendo o mesmo arquivo ainda alocam memória de vez em quando na thread de áudio, por uma trava do Tracktion. Está na issue #40.
- Compilar o Signalsmith dentro do Tracktion muda o modo de esticar padrão dos clipes novos. O nosso código precisa criar todo clipe com o esticamento do Tracktion desligado.
- Mudar a velocidade ao vivo, com a mão, fica de fora. Se o DJ humano da fase 5 precisar disso, será outra decisão.
- A implementação é da fase 1, na tarefa F1-17 do [plano](../plano-fases-0-e-1.md), que a adiantou da fase 3A.
- **Nota de 27/12/2026 (#432):** a mudança de tom, de -2 a +2 semitons, usa a mesma preparação, mas não o transpositor do Signalsmith (`setTransposeSemitones`). Com senoides de 41 Hz a 3,5 kHz, ele errou a frequência em até cerca de 1,4 Hz e baixou o nível em até 10%. O erro em Hz não diminui no grave: em 440 Hz são até 4 centésimos de semitom, e em 41 Hz, até 58, mais de meio semitom. Mudar só a velocidade é exato. Por isso a música é esticada por `velocidade / 2^(tom / 12)` e depois reamostrada por `2^(tom / 12)`, com um filtro nosso (`media/Resampler`). Medido com 55 e 440 Hz, o erro ficou abaixo de 0,2 centésimo de semitom.
