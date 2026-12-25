# 0005. Pedido da IA em um rascunho do projeto

- Estado: Aceita
- Data: 2026-12-19
- Com a música tocando: ver o [ADR 0012](0012-pedido-da-ia-com-musica-tocando.md) (proposta)

## Contexto
A RF-12 pede que as mudanças da IA fiquem em um passo de desfazer por pedido, com ou sem aprovação antes. Um pedido leva segundos ou minutos, e a pessoa pode editar enquanto isso.

O barramento tem duas formas de juntar comandos, e nenhuma serve:

- **Transação aberta** (`beginTransaction`), feita para um arraste. Em um teste com ela aberta durante um pedido, um único desfazer apagou também a edição da pessoa, o arraste dela foi recusado com `GroupAlreadyActive`, e um desfazer no meio dividiu o resto do pedido em dois passos.
- **Grupo atômico** (`executeGroup`), que exige todos os comandos de uma vez. A IA precisa ver o resultado de uma ferramenta para decidir a próxima.

## Decisão
1. Cada pedido abre um **rascunho**: uma cópia do projeto em memória, com a revisão de onde saiu. Há um rascunho por vez.
2. As ferramentas de edição e de leitura da IA atuam no rascunho, com os mesmos comandos e validações do projeto. Desfazer e refazer pedidos pela IA também ficam só nele.
3. A pessoa continua editando o projeto. O rascunho não bloqueia os arrastes nem entra no desfazer dela.
4. No fim, os comandos do rascunho são aplicados ao projeto com `executeGroup`, como um passo só, com o nome do pedido. No modo de aprovação, isso espera o aceite. No modo direto, é automático. Se houver um arraste em andamento, a aplicação espera ele terminar. Um pedido que não mudou nada não cria passo de desfazer.
5. Há **conflito** quando um objeto mudou nos dois lados desde a revisão de origem, ou quando um comando deixa de ser válido. Nesse caso nada é aplicado: a interface mostra o que conflita e oferece refazer o pedido sobre o projeto atual ou descartar.
6. Cancelar, recusar ou trocar de projeto descarta o rascunho, sem efeito no projeto.
7. Salvar e exportar pedidos pela IA ficam para depois da aplicação, porque usam o projeto real.

## Alternativas
- **Deixar a transação aberta durante o pedido:** é o caso que falhou no teste acima.
- **Aplicar cada ferramenta no projeto e marcar os passos com o pedido:** a pessoa veria a mudança ao vivo, mas desfazer o pedido exigiria tirar passos do meio do histórico quando houvesse edições dela entre eles.
- **Bloquear a edição manual durante o pedido:** simples, mas a pessoa ficaria parada esperando a IA.
- **Juntar os conflitos automaticamente:** pode ser estudado depois. Começar recusando evita perder trabalho em silêncio.

## Consequências
- Aprovar e aplicar direto usam o mesmo caminho.
- `executeGroup` já confere tudo em uma cópia antes de aplicar, e a carga de um retrato no barramento vem com a F1-3. Falta guardar os comandos do rascunho e os objetos alterados desde a revisão de origem.
- No modo direto, a pessoa vê o resultado no fim do pedido, e não ferramenta por ferramenta. O chat mostra o andamento.
- A meta da RNF-05 passa a valer para a confirmação no rascunho.
- O motor toca o projeto, não o rascunho. Ouvir a proposta antes de aceitar fica em aberto e precisa de outra decisão.
- A implementação é da fase 2. Na fase 1, nada muda.
