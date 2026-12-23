# Transição entre duas músicas (`mix/`)

Biblioteca C++20 (alvo `mix`) que calcula como passar de uma música para outra. Recebe as duas análises de `media/` (`AudioAnalysis`) e devolve um plano. É só conta: não lê arquivo, não guarda estado e não conhece o projeto, os comandos nem o motor. As decisões estão no [ADR 0009](../docs/adr/0009-transicao-entre-musicas.md).

Por enquanto existe só essa conta. Montar a transição no projeto com comandos (F1-18) e ordenar a fila (F1-19) vêm depois.

## Uso (`Transition.h`)

`planTransition(saindo, entrando, opções)` devolve um destes três planos:

| Plano | Quando | O que diz |
| --- | --- | --- |
| `AlignedTransition` | A segunda precisa mudar no máximo 6% de velocidade (0,94 a 1,06) | As duas tocam juntas: a velocidade da segunda e o ponto exato em que ela entra |
| `FadeTransition` | A diferença passa de 6% | Elas não tocam juntas: a primeira some no fim de um bloco e a segunda começa ali, na velocidade original |
| `Refusal` | Não dá para confiar na batida | O motivo e, quando é de uma só, qual das músicas |

Todas as posições são em amostras da própria música, na velocidade original. As duas precisam ter sido analisadas na mesma taxa.

| Opção | Padrão | Significado |
| --- | --- | --- |
| `beats` | 16 | Tamanho da transição e dos blocos: 8, 16 ou 32 batidas |
| `fadeOutBeats` | 8 | Só no `FadeTransition`: batidas em que a primeira some |
| `fadeInBeats` | 4 | Só no `FadeTransition`: batidas em que a segunda sobe |

Opção fora da faixa ou taxas diferentes lançam `std::invalid_argument`.

## Como a conta é feita

1. **Onde sair e entrar.** Sai no último bloco da primeira e entra no primeiro bloco da segunda. Blocos com algum compasso 20 dB abaixo da média da música não contam, porque ali ela já está acabando.
2. **Velocidade.** A análise marca as batidas de 20 em 20 ms, então o BPM médio erra demais. `fitBeats` passa uma reta pelas batidas da transição em cada música, e a velocidade sai da comparação das duas retas.
3. **Metade e dobro contam como iguais.** Uma música de 70 BPM entra em uma de 140 com velocidade 1, com uma batida da lenta para cada duas da rápida.
4. **Conferência.** Se algum par de batidas marcadas ficar a mais de 35 ms, o plano é recusado (`BeatsApart`), porque soaria como uma batida dupla.

## Limites conhecidos

- **Desencontro de até 23 ms.** Em 20.000 pares simulados, com batida perfeita e 16 batidas de transição, 1% passou de 13 ms e o pior chegou a 23 ms. O erro vem do passo de 20 ms da análise. O ADR 0009 mediu 15 ms em 300 pares.
- **A conferência compara as marcas, não o som.** Se a análise marcar todas as batidas atrasadas ou no contratempo, o plano sai errado sem aviso.
- **A análise pode ler o dobro da velocidade.** Com um prato entre as batidas, músicas geradas de 70 e 90 BPM foram lidas como 140 e 180. A velocidade ainda sai certa, porque o dobro conta como igual. Mas, se for a primeira música, a transição dura metade do esperado.
- Os limites de 6%, 35 ms e 20 dB só foram testados com áudio e grades geradas por código. Falta ajustá-los ouvindo.

## Testes

`scripts/check.sh --so '^mix\.'`. Os testes montam grades de batidas à mão e comparam o plano com os andamentos exatos, sem rodar o modelo.
