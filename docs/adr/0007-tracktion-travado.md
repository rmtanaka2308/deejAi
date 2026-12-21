# 0007. Tracktion travado na versão atual

- Estado: Aceita
- Data: 2026-12-19

## Contexto
O [ADR 0003](0003-tracktion-engine.md) fixou o Tracktion em um commit e deixou aberta a troca "por um motivo concreto". O último lançamento oficial é o 3.2.0, de maio de 2025. O commit que usamos é de 17/12/2026, se identifica como 3.5.0 e está 476 commits à frente dele. Cada atualização obriga a reaplicar as nossas correções e repetir a prova de carga. Com o time-stretch fora do Tracktion ([ADR 0004](0004-time-stretch-pre-renderizado.md)), as novidades dele pesam menos para nós.

## Decisão
1. O Tracktion fica no commit `7fc40718905c2e98804584831725cb39810681e5`. Não acompanhamos as versões novas.
2. Defeito que nos afeta é corrigido por nós, nessa versão, com as regras do ADR 0003: um arquivo por correção, com motivo e teste que falha sem ela.
3. Se o Tracktion já tiver corrigido o mesmo defeito, podemos copiar só aquela correção, como mais um arquivo nosso.

Trocar de versão passa a exigir uma decisão nova do dono do projeto, em um registro novo.

## Alternativas
- **Voltar para o 3.2.0, o último lançamento oficial:** não traz a Signalsmith, exige repetir os testes do motor e não há garantia de que funcione com o JUCE 9.
- **Acompanhar as versões novas:** traz correções de graça, mas também mudanças que podem quebrar o que já foi testado.

## Consequências
- O motor não muda por baixo de nós, e os testes já feitos continuam valendo.
- Correções de falhas e de segurança deles não chegam sozinhas. Cabe a nós ver se alguma nos afeta.
- O JUCE também fica preso ao que esta versão aceita. Atualizar o JUCE pode exigir uma correção nossa no Tracktion.
- O build ainda baixa o código do GitHub do Tracktion. Se ele sair do ar, uma máquina nova não compila. Guardar uma cópia nossa está na issue #58.
