# 0004. Time-stretch preparado por nós, antes de tocar

- Estado: Proposta
- Data: 2026-12-19

## Contexto
O deejAi emenda músicas com BPMs diferentes. O [ADR 0003](0003-tracktion-engine.md) manda rever a escolha do Tracktion se o time-stretch não aguentar as emendas. O [teste F1-14](../relatorios/f1-14-time-stretch.md) mostrou que o time-stretch de dentro do Tracktion não aguenta: as músicas ficam de 10 a 14 ms fora de sincronia, há até 110 ms de silêncio na volta do loop e, em tempo real com Signalsmith e 32 faixas, o áudio passa do prazo. O resto do motor passou.

## Decisão
1. Manter o Tracktion como motor. O time-stretch dele não é usado.
2. Esticar o áudio em segundo plano com o Signalsmith Stretch (MIT), que já vem no código do Tracktion que usamos. O Tracktion recebe o arquivo pronto e toca como áudio comum.
3. O arquivo esticado é cache: fica em `cache/`, pode ser apagado e refeito, e não entra no `projeto.json`.

## Alternativas
- **Corrigir o time-stretch do Tracktion:** são vários defeitos abertos, e o do tempo real exige mexer na base do motor.
- **Motor próprio sobre o JUCE:** continua como plano B. Custa refazer clipes, transporte, mixagem e efeitos para resolver um problema que esta proposta já resolve.
- **Rubber Band:** pode soar melhor, mas é dependência nova e não foi medido. A troca fica isolada na preparação do arquivo, então pode ser reavaliada na fase 3A.

## Consequências
- As batidas ficam a menos de 1 ms do lugar, sem buracos nem estalos a mais.
- Mudar o BPM não é instantâneo: cerca de 4 s por música de 4 minutos, em um núcleo. A interface precisa mostrar o preparo e dizer o que se ouve enquanto isso.
- Cada música esticada ocupa cerca de 69 MB de cache por BPM, e o cache precisa de um limite.
- Mudar a velocidade ao vivo, com a mão, fica de fora. Se o DJ humano da fase 5 precisar disso, será outra decisão.
- A implementação é da fase 3A. Na fase 1, nada muda.
