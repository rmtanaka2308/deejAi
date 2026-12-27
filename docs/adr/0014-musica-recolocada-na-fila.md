# 0014. Como guardar uma música que voltou para a fila

- Estado: Aceita
- Data: 2026-12-26

Completa o [ADR 0010](0010-fila-da-sala.md) (onde vive a fila), que continua valendo.

## Contexto

Uma música abaixo de “Já tocaram” pode voltar para a fila (#285). Em 25/12/2026, o dono do projeto decidiu que o trecho já tocado continua igual na mixagem salva e exportada: nasce uma entrada nova, e a tela esconde a antiga de “Já tocaram”.

A mesma música pode estar duas vezes na fila de propósito. Por isso, `mediaId` não diz se a segunda é uma repetição ou a volta da primeira, e o projeto precisa guardar isso.

## Decisão

**A entrada nova aponta para a antiga.** `QueueEntry` ganha um campo opcional, `replacesEntryId`, com o `id` da entrada que ela substitui. A antiga não muda: fica na fila, com o clipe e a transição que tocaram.

```json
"queue": [
  { "id": "qa", "fileName": "a.wav", "fixed": false },
  { "id": "qb", "fileName": "b.wav", "fixed": false },
  { "id": "qc", "fileName": "a.wav", "fixed": false, "replacesEntryId": "qa" }
]
```

Ids encurtados, e `mediaId` e `clipId` omitidos.

- **Só ao criar.** `add_to_queue` recebe `replacesEntryId`, e nenhum outro comando muda o campo.
- **O que é recusado:** apontar para uma entrada que não está na fila, para si mesma ou para uma que já foi substituída. Um arquivo com um círculo de entradas também é recusado.
- **Pode repetir.** A nova também toca e volta: C substitui B, que substituiu A.
- **A antiga pode sair da fila**, sozinha ou com o clipe ou a faixa dela. A nova fica e perde a referência no mesmo passo. Desfazer traz as duas coisas de volta.
- **Quem esconde é a tela, e só em “Já tocaram”.** Se a pessoa voltar para antes da antiga, ela aparece entre as próximas, porque vai tocar de novo.
- **`core/` não sabe o que já tocou.** Quem confere se a música já terminou é a Sala.

## Alternativas

| Alternativa | Por que não |
| --- | --- |
| Mover a própria entrada de volta | Tira a música do ponto em que ela tocou e muda a mixagem que a pessoa ouviu |
| Uma marca de “escondida” na entrada antiga | São duas entradas para manter de acordo. Tirar a nova da fila deixaria a antiga escondida para sempre |
| Deduzir pela mídia repetida | Confunde uma repetição de propósito com a volta de uma música |
| Recusar a saída da antiga enquanto a nova existe | Também impediria apagar o clipe ou a faixa dela |

## Consequências

- **Formato salvo:** o campo só é gravado quando existe, e `formatVersion` continua 1. Um projeto antigo abre e é gravado igual. Já uma versão antiga do app recusa um projeto que tenha o campo, como aconteceu com o do [ADR 0013](0013-escolha-de-transicao.md).
- **Conflito com a IA:** se a pessoa e a IA recolocarem a mesma música, o pedido conta como um conflito só, com o nome da antiga.
- **A fila cresce** a cada volta, porque a antiga continua nela. O limite de músicas não muda, porque só conta as que ainda vão tocar.
- **Por enquanto,** só a IA recoloca uma música, com `add_to_queue` e o `songId` da que já tocou. O botão e o arraste na tela chegam no próximo pull request da #285.
