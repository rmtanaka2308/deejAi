# Como revisar

Vale para quem revisa um pull request: Claude, Codex ou Antigravity. Quem escreveu o código não o revisa; quem revisa cada mudança está em [AGENTS.md](AGENTS.md#papéis).

## Antes de ler o código

- Leia a issue e os critérios de aceite. O pull request é julgado contra eles e contra [docs/engenharia.md](docs/engenharia.md).
- Não aprove com base no relato do autor. A prova de que tudo passa é a CI verde no commit revisado; se ela ainda estiver rodando, revise e diga que a aprovação depende dela.
- Rode você mesmo os testes da área alterada (`scripts/check.sh --so`) e o que for preciso para provar um achado. Rode `scripts/check.sh` completo só se a CI pulou a compilação de código.
- Quando a tarefa exigir testes de aceite (passo 3 do `AGENTS.md`), confira se são os que Claude aprovou antes do código. Se mudaram, o autor precisa explicar por quê.

## O que impede a integração

Só estes problemas, porque o resto custa mais em rodadas do que vale:

- queda, travamento ou perda de dados;
- som errado que dá para ouvir, em um uso plausível;
- resultado errado apresentado como certo;
- falha de segurança ou de privacidade;
- quebra de uma das "Regras que não se quebram" do `AGENTS.md` ou de um critério de aceite;
- teste desligado, pulado ou afrouxado para passar.

O resto vira issue, com o caso que provoca o problema, e não segura o pull request.

## Como escrever um achado

- Toda afirmação sobre comportamento traz arquivo e linha como prova, e o caso concreto que dá errado (entrada, estado, resultado). Sem isso, o achado não conta.
- Diga se impede a integração ou se é detalhe.
- Estilo e nomes são detalhe. Mande no máximo cinco.
- Não peça mudança fora do escopo da tarefa.

## Como responder a um achado

Quem corrige confere cada achado antes de mudar o código. Se ele não se confirmar, responda com a prova em vez de obedecer. Se autor e revisor não concordarem, Claude decide; se Claude for um dos dois, decide um terceiro agente.

## Rodadas

No máximo duas. Na primeira, cada revisor lê tudo e manda todos os achados de uma vez. A segunda confere só as correções e o que elas mudaram, sem achado novo fora disso, a menos que seja um dos problemas que impedem a integração.

Se ainda houver problema sério depois da segunda rodada, o código não entra: Claude para as correções e muda a abordagem, divide a tarefa ou leva a escolha ao dono do projeto.
