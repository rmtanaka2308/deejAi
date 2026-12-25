# Registro de decisões de arquitetura

Cada decisão técnica difícil de reverter tem um arquivo `NNNN-titulo-curto.md` nesta pasta. Decisões de produto ficam em [engenharia.md](../engenharia.md).

Uma decisão aceita não é reescrita. Se mudar, um registro novo a substitui e o antigo aponta para ele.

## Aguardando aceite

- [0013. Onde guardar a transição que a pessoa escolheu](0013-escolha-de-transicao.md)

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
