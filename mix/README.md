# Transição entre duas músicas (`mix/`)

Biblioteca C++20 (alvo `mix`) que calcula como passar de uma música para outra. Recebe as duas análises de `media/` (`AudioAnalysis`) e devolve um plano. É só conta: não lê arquivo, não guarda estado e não conhece os comandos nem o motor. Do projeto, só usa o formato dos pontos de uma curva. As decisões estão no [ADR 0009](../docs/adr/0009-transicao-entre-musicas.md).

Por enquanto existe só essa conta. Montar a transição no projeto com comandos (F1-18) e ordenar a fila (F1-19) vêm depois.

## Uso (`Transition.h`)

`planTransition(saindo, entrando, opções, velocidade)` devolve um destes três planos:

| Plano | Quando | O que diz |
| --- | --- | --- |
| `AlignedTransition` | A segunda precisa mudar no máximo 6% de velocidade (0,94 a 1,06) | As duas tocam juntas: a velocidade da segunda e o ponto exato em que ela entra |
| `FadeTransition` | A diferença passa de 6% | A **Subida**: a primeira some no fim de um bloco enquanto a segunda sobe, na velocidade original. Diz onde cada curva começa e acaba e quando os graves da segunda entram |
| `Refusal` | Não dá para confiar na batida | O motivo e, quando é de uma só, qual das músicas |

`velocidade` é quantas vezes mais rápido que o original a primeira já está tocando (1 por padrão), porque dentro de um grupo ela pode estar esticada. A segunda acompanha a primeira como ela soa, e os 6% contam sobre o original da segunda. Em um grupo de 120 BPM, uma de 126 passa para uma de 114 tocando junto.

Todas as posições são em amostras do original da própria música. As duas precisam ter sido analisadas na mesma taxa.

| Opção | Padrão | Significado |
| --- | --- | --- |
| `beats` | 16 | Tamanho da transição e dos blocos: 8, 16 ou 32 batidas |
| `sharedBeats` | 4 | Só na Subida: batidas da primeira em que as duas soam juntas. 2, 4 ou 8; o 8 pede blocos de 16 ou mais |

Argumento fora da faixa ou taxas diferentes lançam `std::invalid_argument`.

### Subida

| `sharedBeats` | A primeira some em | A segunda entra depois de | e sobe em | De 101 para 130 BPM |
| --- | --- | --- | --- | --- |
| 2 | 3 batidas | 1 batida | 3 batidas | 2,0 s |
| 4 | 5 | 1 | 6 | 3,4 s |
| 8 | 10 | 2 | 12 | 6,7 s |

A saída e a entrada contam nas batidas da primeira, e a subida nas da mais rápida das duas. Os graves da segunda entram ao longo de 1 batida da primeira, em volta do ponto em que ela acaba. O dono do projeto só ouviu a de 4 batidas, para uma música mais rápida e para uma mais lenta.

`volumeRise(início, fim)` e `volumeFall(início, fim)` dão a forma dessas curvas como pontos `[batida, dB]` da curva de volume do projeto. O volume segue seno ao quadrado, e a curva do projeto é reta em dB entre os pontos. Com 7 pontos ela fica a até 0,5 dB dessa forma, metade do 1 dB que se começa a notar em música. Uma busca numérica não achou jeito de fazer isso com 6. Abaixo de −40 dB ela só precisa continuar abaixo, porque a outra música, quase no volume cheio, cobre. As pontas são silêncio exato e 0 dB.

## Como a conta é feita

1. **Onde sair e entrar.** Sai no último bloco da primeira e entra no primeiro bloco da segunda. Blocos com algum compasso 20 dB abaixo da média da música não contam, porque ali ela já está acabando.
2. **Velocidade.** A análise marca as batidas de 20 em 20 ms, então o BPM médio erra demais. `fitBeats` passa uma reta pelas batidas da transição em cada música, e a velocidade sai da comparação das duas retas.
3. **Metade e dobro contam como iguais.** Uma música de 70 BPM entra em uma de 140 com velocidade 1, com uma batida da lenta para cada duas da rápida.
4. **Conferência.** Se algum par de batidas marcadas ficar a mais de 35 ms, o plano é recusado (`BeatsApart`), porque soaria como uma batida dupla.

## Limites conhecidos

- **Desencontro de até 23 ms.** Em 20.000 pares simulados, com batida perfeita e 16 batidas de transição, 1% passou de 13 ms e o pior chegou a 23 ms. O erro vem do passo de 20 ms da análise. O ADR 0009 mediu 15 ms em 300 pares.
- **A conferência compara as marcas, não o som.** Se a análise marcar todas as batidas atrasadas ou no contratempo, o plano sai errado sem aviso.
- **A análise pode ler o dobro da velocidade.** Com um prato entre as batidas, músicas geradas de 70 e 90 BPM foram lidas como 140 e 180. A velocidade ainda sai certa, porque o dobro conta como igual. Mas, se for a primeira música, a transição dura metade do esperado.
- O dono do projeto aprovou ouvindo os limites de 6% e de 35 ms. O de 20 dB só foi testado com grades geradas por código.
- **A Subida abaixa o som no meio.** Pela conta das curvas, o volume somado cai cerca de 6 dB nos pares aprovados e até 7,7 dB quando a segunda é mais lenta.

## Testes

`scripts/check.sh --so '^mix\.'`. Os testes montam grades de batidas à mão e comparam o plano com os andamentos exatos, sem rodar o modelo.
