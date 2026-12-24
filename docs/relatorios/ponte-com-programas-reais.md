# A ponte com os programas de verdade

- **Data:** 24/12/2026
- **Tarefa:** parte de #76 (RF-11, RNF-06, RNF-09)
- **Onde:** Windows 11, com a ponte e o Node 26.15.1 que vão na pasta do app
- **Programas:** Claude Code 2.1.357 e 2.1.259, a versão mínima que aceitamos. O Codex não está instalado neste computador.
- **Gasto:** 20 pedidos curtos, todos com o modelo Haiku

## Resposta curta

A ponte funciona com o Claude Code de verdade, e o isolamento segurou tudo o que foi tentado. Três defeitos que os agentes de mentira escondiam foram corrigidos. O Codex continua sem conferência.

## O que foi visto

| Pergunta | Resposta |
| --- | --- |
| Conversa inteira | Funciona: ferramenta em 2,0 s, resposta completa em 2,7 s. O texto chega aos poucos. |
| Só as nossas ferramentas | Sim. O programa anunciou só a ferramenta e o servidor de teste, e nenhuma skill. |
| Arquivos | Não leu, não criou e não recebeu um arquivo citado com `@`. |
| Instruções e servidores da pasta | Não seguiu um `CLAUDE.md` nem um `AGENTS.md`, e não iniciou o servidor de um `.mcp.json`. |
| As armadilhas valem? | Sim. O mesmo programa, sem a ponte, leu o arquivo, seguiu os dois e iniciou o servidor. |
| Ferramenta aprovada e recusada | As duas chegam certas. Na recusa, a IA explicou o motivo e não insistiu. |
| Parar no texto ou na ferramenta | Para na hora. O servidor recebe o cancelamento, e a conversa segue. Parar sem nada em andamento não estraga a próxima resposta. |
| Encerrar no meio de uma resposta | 0,7 s, sem processo e sem pasta sobrando. O token não apareceu em nenhum arquivo da pasta temporária. |
| A ponte cai | O agente sai sozinho em 1 a 3 s, mesmo sem o app para encerrá-lo. |
| Sem internet | Primeiro aviso em 2 a 6 s e 10 novas tentativas. A falha final vem em cerca de 3 minutos, como falta de internet. |
| `resetsAt` | Vem em segundos, como a ponte já lia. |
| Aviso de limite | Vem antes do resultado. Apareceu sem forçar. |
| Versão mínima | A 2.1.259 funciona, inclusive a ferramenta, a recusa e o arquivo citado com `@`. Não precisa subir. |
| Codex | A ponte diz que ele não está instalado, e continua trancado. |

## O que foi corrigido

O agente de mentira agora imita cada caso, e há um teste para cada um.

1. **Conexão cortada:** quando a conexão com o app caía de repente, a ponte quebrava antes de encerrar o agente e apagar a pasta dele.
2. **Parar no meio de uma ferramenta:** o programa escreve, em inglês, um resultado para o modelo ler. A ponte o repassava como se fosse da ferramenta.
3. **Ferramenta que falha:** o resultado vinha em outro formato, um texto solto em vez de uma lista. Agora é sempre uma lista.

O teste de falta de internet também passou a usar o erro que o programa mandou, `server_error`, e não o que supúnhamos.

## O que a tela do chat precisa saber

- **Silêncio enquanto a IA pensa:** em um pedido de texto longo, o primeiro texto levou cerca de 14 s, e a ponte não manda nada nesse tempo. A tela precisa mostrar que a IA está trabalhando desde o envio.
- **Sem internet:** são 10 avisos em 3 minutos. A tela deve trocar o aviso, e não empilhar, e deixar parar.
- **Aviso de limite:** o programa avisa a partir de 75% de uso, e o nosso texto diz "perto do fim". Pode soar cedo demais.

## O que não foi verificado

- Codex: tudo além de "não está instalado".
- Linux.
- Limite esgotado, conta sem login ou bloqueada no meio da conversa, e internet que cai durante uma resposta.
- Configurações, instruções e ganchos na pasta da própria conta. A conta usada não tinha, e não mexemos nela.
- Se o token aparece em algum arquivo da pasta da conta. Ela guarda o login, então não foi vasculhada.
- O app inteiro. Aqui um roteiro fez o papel do app, com um servidor de ferramentas de teste.

## Como repetir

O roteiro gasta um pouco do plano, então uma pessoa o roda à mão. Ele não entra na CI.

1. Compile o app. No Windows: `build.cmd debug`.
2. Instale o Claude Code e entre na conta com `claude auth login`.
3. Na raiz do repositório, rode as partes que quiser, trocando a pasta da conta pela sua:

```
node bridge/manual/checkRealAgents.mjs --app out/wd/app/deejai_app_artefacts/Debug --conta <pasta de configuração do Claude Code> conta conversa
```

A pasta da conta costuma ser `.claude`, dentro da sua pasta de usuário. O roteiro só a informa ao programa e não abre os arquivos dela.

| Parte | Pedidos | O que confere |
| --- | --- | --- |
| `conta` | 0 | a ponte usa a conta escolhida |
| `conversa` | 3 | ferramenta, texto aos poucos e recusa |
| `controle` | 1 | sem a ponte, as armadilhas da próxima parte pegam |
| `isolamento` | 3 | arquivos, ferramentas, `CLAUDE.md` e servidor da pasta |
| `citacao` | 1 | arquivo citado com `@` |
| `parar` | 2 | parar no texto e seguir a conversa |
| `parar-ferramenta` | 2 | parar na ferramenta, e `AGENTS.md` |
| `encerrar` | 1 | processos, pasta e token |
| `queda` | 0 | a ponte cai e o agente sai |
| `sem-internet` | 0 | erro e tempo; leva uns 6 minutos |

Cada linha começa com `ok` ou `FALHOU`. As respostas da IA mudam de uma vez para outra, então leia o que ela disse antes de concluir que algo quebrou.

Para testar outra versão do Claude Code, use `--programa <caminho do programa>`. Com `--guardar`, o roteiro mantém a gravação do que o programa mandou. Ela pode ter identificadores da conta: leia só no seu computador e apague depois.
