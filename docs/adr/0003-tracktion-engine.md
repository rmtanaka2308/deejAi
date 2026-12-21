# 0003. Tracktion Engine com correções nossas

- Estado: Aceita. O [ADR 0007](0007-tracktion-travado.md) substitui só a parte sobre atualizar o Tracktion
- Data: 2026-12-19

## Contexto
A fase 1 precisa de clipes, transporte, mixagem, efeitos e exportação. Escrever isso do zero é o maior risco de prazo do projeto. O [teste da F0-4](../relatorios/f0-4-audio.md) e a [prova de carga](../relatorios/f0-4-carga.md) mostraram que o Tracktion aguenta a nossa meta de 32 faixas com 4 efeitos, mas tem um defeito que corta o som ao mover ou dividir clipes. O Tracktion não aceita pull requests de fora.

## Decisão
1. Usar o Tracktion Engine em um commit fixo, sob GPLv3.
2. Corrigir no nosso repositório o que for preciso. Cada correção é um arquivo separado, com o motivo, o link do relato, se houver, e um teste que falha sem ela. O build aplica as correções e para com erro se alguma não encaixar.
3. O modelo do projeto, o `projeto.json` e o desfazer são nossos. O projeto do Tracktion (`Edit`) é montado a partir do nosso modelo, em um sentido só, e o desfazer dele não é usado. Nenhum tipo do Tracktion aparece na interface, no contrato de comandos ou no arquivo salvo.
4. A RNF-02 vale sem exceção para o nosso código. As travas internas do Tracktion são aceitas enquanto a prova de carga passar. Alocações dele na thread de áudio só são aceitas no aquecimento, antes de o som começar.

## Alternativas
- **Motor próprio sobre o JUCE:** controle total da thread de áudio, mas clipes, linha do tempo, automação e time-stretch ficariam por nossa conta. Continua sendo o plano B.
- **Tracktion sem mexer no código dele:** exigiria contornos para cada defeito e dependeria do prazo deles.
- **Outros motores e aplicativos:** nenhum serve para o nosso caso. A comparação está na prova de carga.

## Consequências
- A fase 1 começa com muita coisa pronta, e boa parte das fases 3 e 4 também.
- Atualizar o Tracktion dá trabalho: é preciso reaplicar as correções e repetir a prova de carga. Só atualizamos por um motivo concreto.
- Manter dois modelos iguais é um risco conhecido, que o projeto MAGDA enfrentou. Por isso, um teste compara o `Edit` atualizado aos poucos com outro montado do zero.
- Esta decisão volta para o dono do projeto se uma correção exigir mudar a base do motor (como ele remonta ou agenda o áudio), se a prova de carga falhar sem correção pequena ou se o time-stretch não aguentar as emendas da fase 3.
