# Registro de decisões de arquitetura

Cada decisão técnica difícil de reverter tem um arquivo `NNNN-titulo-curto.md` nesta pasta. Decisões de produto ficam em [engenharia.md](../engenharia.md).

Uma decisão aceita não é reescrita. Se mudar, um registro novo a substitui e o antigo aponta para ele.

## Modelo

```markdown
# NNNN. Título

- Estado: Proposta | Aceita | Substituída por NNNN
- Data: AAAA-MM-DD

## Contexto
O problema e o que limita a escolha.

## Decisão
O que será feito.

## Alternativas
O que foi considerado e por que não serviu.

## Consequências
O que fica melhor, o que fica pior e o que observar.
```

## Índice

| # | Decisão | Estado | Data |
| --- | --- | --- | --- |
| [0001](0001-juce-9.md) | JUCE 9 | Aceita | 2026-12-19 |
| [0002](0002-react-no-webview.md) | React no WebView | Aceita | 2026-12-19 |
| [0003](0003-tracktion-engine.md) | Tracktion Engine com correções nossas | Aceita | 2026-12-19 |
| [0004](0004-time-stretch-pre-renderizado.md) | Time-stretch preparado por nós, antes de tocar | Aceita | 2026-12-19 |
| [0005](0005-pedido-da-ia-em-rascunho.md) | Pedido da IA em rascunho | Aceita | 2026-12-19 |
| [0006](0006-operacoes-longas-como-trabalhos.md) | Operações longas como trabalhos com progresso | Aceita | 2026-12-19 |
| [0007](0007-tracktion-travado.md) | Tracktion travado na versão atual | Aceita | 2026-12-20 |
| [0008](0008-analise-beat-this-e-libkeyfinder.md) | Análise com Beat This! e libkeyfinder | Aceita | 2026-12-20 |
| [0009](0009-transicao-entre-musicas.md) | Como gravar e tocar a transição entre duas músicas | Aceita | 2026-12-23 |
| [0010](0010-fila-da-sala.md) | Onde vive a fila da Sala e quem monta o que vem depois | Aceita | 2026-12-23 |
| [0011](0011-shadcn-ui-nas-telas-novas.md) | shadcn/ui nas telas novas | Aceita | 2026-12-24 |
| [0012](0012-pedido-da-ia-com-musica-tocando.md) | Pedido da IA com a música tocando | Aceita | 2026-12-25 |
| [0013](0013-escolha-de-transicao.md) | Onde guardar a transição que a pessoa escolheu | Aceita | 2026-12-25 |
| [0014](0014-musica-recolocada-na-fila.md) | Como guardar uma música que voltou para a fila | Aceita | 2026-12-26 |
| [0015](0015-stems-com-demucs.md) | Separação em stems com Demucs | Aceita | 2026-12-27 |
| [0016](0016-musica-com-partes-separadas.md) | Como uma música da Sala toca com as partes separadas | Aceita | 2026-12-27 |
| [0017](0017-transicao-por-partes.md) | Como guardar a transição por partes | Aceita | 2026-12-29 |
| [0018](0018-openrouter.md) | OpenRouter com modelos gratuitos e ferramentas locais | Proposta | 2026-12-29 |
