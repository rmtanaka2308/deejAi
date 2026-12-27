# Plano das fases 0 e 1

- Estado: fase 0 encerrada pelo dono do projeto em 2026-12-19. A fase 1 foi refeita em 2026-12-20 para entregar a Sala simples
- Data: 2026-12-19, revisto em 2026-12-20

Cada tarefa vira uma issue e as escolhas técnicas viram registros em [adr](adr/README.md).

## Escolhas técnicas

| Tema | Escolha | Por quê |
| --- | --- | --- |
| Framework | JUCE 9.0.7, sob AGPLv3, no lugar do JUCE 8 | A linha 8 só recebe correções de segurança. A 9 tem pacote TypeScript oficial para o WebView e mais proteção contra arquivos de áudio malformados |
| Linguagem e compilador | C++20, MSVC 2022 no Windows, Clang no Linux | Suportados pelo JUCE 9. O Clang no Linux permite usar o RealtimeSanitizer |
| Build | CMake com presets e Ninja | O mesmo comando no PC, na CI e para os agentes |
| Dependências C++ | vcpkg em modo manifesto, com versão fixada | FFmpeg com MP3 (LAME) no Windows e no Linux sem compilar à mão |
| Testes C++ | Catch2 | Simples e bem conhecido pelos agentes |
| Interface | React, TypeScript, Vite e npm | Padrão de mercado; o npm já vem com o Node |
| Testes da interface | Vitest e Playwright, com um motor simulado | Testa a interface sem abrir o app nativo |
| Motor de áudio | Tracktion Engine em commit fixo, com correções nossas ([ADR 0003](adr/0003-tracktion-engine.md)) | Traz pronto o grosso da fase 1 e passou na prova de carga |
| Estado e desfazer | ValueTree e UndoManager do JUCE, escondidos atrás do barramento de comandos | Evita escrever um desfazer próprio e permite trocar depois sem afetar o resto. O UndoManager será configurado para não descartar passos antigos |
| Contrato entre motor e interface | Comandos descritos em JSON Schema, com tipos TypeScript gerados | O servidor MCP (fase 1B) reaproveita o mesmo contrato (RF-10) |
| Linha do tempo | Desenhada em canvas; React cuida do resto | Milhares de elementos HTML não ficariam fluidos |

## Fase 0: fundação

| Tarefa | Entrega | Critério de aceite | Quem | Depende de |
| --- | --- | --- | --- | --- |
| F0-1 | Projeto CMake com JUCE, janela e página React no WebView | Um comando compila e abre o app no Windows; React e C++ trocam uma mensagem nos dois sentidos | Codex | – |
| F0-2 | CI no Windows e no Linux | Formatação e tipos (`format`) rodam em todo pull request; build e testes completos no Windows e no Linux rodam na `develop` depois de integrar ou no pull request com a etiqueta `com-build`, exceto quando a mudança é só de documentação; a execução sob demanda sempre compila; falha bloqueia a entrada na `develop` | Antigravity | F0-1 |
| F0-3 | Teste de risco da linha do tempo | 32 faixas e 500 clipes com forma de onda, dentro do WebView, com zoom e rolagem: 95% dos quadros abaixo de 16,7 ms neste PC | Antigravity | F0-1 |
| F0-4 | Teste de risco do áudio | Toca um WAV; mede latência e falhas com WASAPI compartilhado e exclusivo; a renderização offline do mesmo WAV bate com o original dentro da tolerância; as mesmas medidas, mais as alocações na thread de áudio, feitas com o [Tracktion Engine](comparativo.md) | Codex | F0-1 |
| F0-5 | Tokens e componentes da [proposta C](design/README.md), escolhida pelo dono do projeto | Cores, tipografia, espaçamento e estados documentados, com contraste AA | Codex 6.3 | – |

Se F0-3 falhar, o trabalho para e a decisão de usar React volta para o dono do projeto.

## Fase 1: Sala simples com chat (MVP)

**Entrega:** a pessoa coloca músicas, aperta tocar e o app mixa sozinho (1A). Depois, ela muda a mixagem pedindo em texto, com a música tocando (1B). A divisão em 1A e 1B é sugestão. As regras estão em [engenharia.md](engenharia.md), em “Sala simples (MVP)”, “Mudar à mão, com sugestões”, “Chat com a IA nos três modos” e “Votos e memória”.

**Prontas:** F1-0 (Tracktion no build), F1-1 (modelo e barramento), F1-2 (contrato), F1-3 (projeto e salvamento) e F1-14 (teste do time-stretch).

As tarefas que já tinham número o mantêm, com o escopo que a Sala precisa.

### 1A: tocar sozinho

| Tarefa | Entrega | Requisitos | Critério de aceite | Quem | Depende de |
| --- | --- | --- | --- | --- | --- |
| F1-4 | Importação por FFmpeg | RF-02, RF-23 | MP3, FLAC e MP4 importados fora da thread de áudio; título e artista lidos quando existem; arquivo corrompido gera aviso, não queda | Antigravity | F1-1 |
| F1-5 | Reprodução de clipes: do nosso modelo para o Tracktion | RF-03, RNF-02 | Mover, cortar e aplicar fades aparece na renderização offline; depois de comandos aleatórios, o projeto do Tracktion atualizado aos poucos é igual ao montado do zero; nenhuma alocação na thread de áudio depois do aquecimento | Codex | F1-0, F1-1, F1-14 |
| F1-15 | **Teste de risco da análise** | RF-16, RNF-08 | Duas bibliotecas comparadas em pelo menos 18 músicas do dono do projeto, de estilos variados: BPM, batidas, primeiro tempo e tom conferidos à mão ou por ouvido, com um clique sobre a batida. O relatório diz onde cada uma erra, quanto demora e a licença do código e dos modelos. O dono do projeto escolhe. Se nenhuma servir, o MVP volta para ele | Antigravity | F1-4 |
| F1-16 | Análise em segundo plano, com cache | RF-16, RF-18, RF-23, RNF-08 | Resultado igual ao do teste de risco; 4 minutos de música analisados em menos de 30 s; confiança guardada; arquivo trocado é analisado de novo | Antigravity | F1-15 |
| F1-17 | Preparo da velocidade antes de tocar | RF-17 | Solução do [ADR 0004](adr/0004-time-stretch-pre-renderizado.md) trabalhando em blocos, com memória e cache limitados; batidas a menos de 1 ms do lugar; cancelar não deixa restos | Codex | F1-5 |
| F1-6 | Transporte da Sala, com placa de som | RF-04, RNF-01 | Tocar, pausar, parar e saltar sem estalo (#57); trocar ou desconectar a saída de som não derruba o app | Codex | F1-5 |
| F1-27 | **Primeira versão para ouvir** | RF-02, RF-03, RF-04 | No app, a pessoa escolhe duas músicas do PC, aperta tocar e ouve uma passar para a outra com um crossfade simples, usando os fades que os clipes já têm. Dá para pausar, parar e trocar as músicas. Arquivo que não abre mostra um aviso. Toda mudança no projeto passa pelo barramento de comandos. A tela é provisória e diz que a batida ainda não é alinhada; a F1-10 a substitui. **O dono do projeto ouve e diz o que muda** | Antigravity | F1-4, F1-6 |
| F1-7 | Volume com automação e master | RF-05, RF-07, RF-13 | Curvas no modelo, com comandos, desfazer, contrato, salvamento e reprodução; resultado conferido por medição; músicas diferentes ficam a no máximo 1 LU do volume alvo (sugestão) | Codex | F1-5 |
| F1-8 | EQ com automação e limitador no master | RF-06, RF-13 | Curvas de EQ com as mesmas partes da F1-7; resposta do EQ medida; a troca de graves não gera estalo; o pico real do master fica abaixo de -1 dBTP com duas músicas no volume máximo (sugestão) | Codex | F1-7 |
| F1-18 | **Transição entre duas músicas** | RF-20, RF-37 | Duas músicas emendadas no começo de um bloco, com troca de graves, crossfade e corte seco, montadas só com comandos do barramento, primeiro em renderização offline e depois **enquanto toca**, com comandos que trocam a próxima música, desfazem e refazem no meio. Batidas alinhadas nos dois casos. Uma sequência com duas velocidades salva, reabre e toca igual, inclusive com o cache apagado, e se recupera de uma queda pelo autosave. ADR antes do código, com a forma de gravar a mixagem e a velocidade no projeto. **O dono do projeto ouve antes de seguir** | Codex | F1-6, F1-8, F1-16, F1-17 |
| F1-19 | Fila e ordem automáticas | RF-30, RF-31, RNF-13 | Um teste para cada regra de ordem, sem votos (ficaram para a fase 2); a música movida à mão fica no lugar; reordenar a fila enquanto toca não corta o som; o atraso do preparo é testado até o fim da música atual, com e sem outra pronta, e segue as quatro saídas do documento | Antigravity | F1-18 |
| F1-26 | Sugestões para quem muda à mão | RF-39 | Dada a fila e a análise, sugere a próxima música, com o motivo, e o tipo e a duração da transição, sem rede nem agente, em menos de 100 ms com 200 músicas na fila (sugestão); desligada, não sugere nada; não muda o projeto antes do aceite; aceitar vira um passo de desfazer; sugestão vencida não pode ser aceita; dispensada, não volta para o mesmo lugar | Antigravity | F1-19 |
| F1-21 | Desenho da tela da Sala, com o chat | RF-09, RF-11, RF-12, RF-29 a RF-31, RF-39 | Protótipo com a sugestão apagada, aceita, dispensada e desligada; transição aberta para mudar à mão; fila vazia, preparando, tocando, trocando e com erro; chat fechado, pensando, mudança feita, esperando aprovação e sem agente; escolha do agente e entre aprovar antes ou aplicar direto; no visual já escolhido e com contraste AA. O dono do projeto aprova | Codex 6.3 | – |
| F1-10 | Estrutura da interface e tela da Sala | RF-01, RF-30, RF-31, RF-39 | Arrastar músicas, tocar, pausar, “próxima”, reordenar, remover, mudar o tipo e a duração de uma transição e aceitar, dispensar ou desligar sugestões, pelo mouse e pelo teclado, com erros compreensíveis. Salvar a mixagem e abrir uma salva. Tudo funciona sem o chat | Antigravity | F1-2, F1-19, F1-21, F1-26, #44, #52 |

### 1B: chat com a IA

| Tarefa | Entrega | Requisitos | Critério de aceite | Quem | Depende de |
| --- | --- | --- | --- | --- | --- |
| F1-22 | Servidor MCP com as ferramentas da Sala | RF-10, RNF-05, RNF-06 | Toda mudança na fila e nas transições que a pessoa faz na Sala tem ferramenta, conferida por uma lista no teste; sugestões ficam de fora. As de edição mudam só o rascunho da #45; enquanto a F1-24 não existir, só o teste aplica o rascunho, e o app não. Parâmetro inválido volta com erro claro. Só aceita conexão local com o token da sessão. Em menos de 100 ms: confirmar a edição no rascunho e, nos trabalhos longos, responder que começou ([ADR 0006](adr/0006-operacoes-longas-como-trabalhos.md)) | Codex | F1-19, #45, #46 |
| F1-23 | Ponte com Claude Code e Codex | RF-11, RNF-06, RNF-09 | A ponte inicia o agente escolhido, e cada um dos dois conversa, usa uma ferramenta de teste e para quando pedido. Isolamento (RNF-06): teste na CI confere que a configuração de cada agente só libera as ferramentas do app, sem arquivo nem terminal, e vale para os dois; no PC, só com o Claude Code de verdade (a conferência do Codex fica para depois da fase 1, por decisão do dono do projeto em 27/12/2026), confere a lista de ferramentas que ele informa e tenta ler e alterar o `projeto.json` e rodar um comando; se um agente não permitir esse isolamento, ele não entra até o dono do projeto decidir; falta de instalação, de login e de crédito aparecem com explicação; nenhum login é guardado; queda da ponte não afeta o som | Antigravity | F1-2 |
| F1-24 | Pedido da IA com a música tocando | RF-12 | ADR antes do código, completando o [ADR 0005](adr/0005-pedido-da-ia-em-rascunho.md) para o projeto que muda enquanto toca. Um pedido vira um passo de desfazer; não muda o que já tocou; a edição da pessoa no meio não se perde; o som não falha. Funciona nos dois jeitos, aprovar antes e aplicar direto. Recusar ou cancelar descarta as edições ainda não aplicadas. Ações que agem na hora, como “próxima”, só rodam depois da aplicação e não são desfeitas; trabalho que passou do ponto sem volta termina, e a resposta do pedido lista o que ficou | Codex | F1-22 |
| F1-25 | Chat na tela da Sala | RF-09, RF-11, RF-12, RF-29 | Escolher o agente; escolher entre aprovar antes e aplicar direto; pedir, ver o andamento, aceitar, recusar, desfazer e parar; depois de cancelar, ver o que ficou; citar uma música ou transição; aviso do que é enviado à IA antes do primeiro pedido; o app funciona igual sem agente | Antigravity | F1-10, F1-21, F1-23, F1-24 |
| F1-13 | Teste de saída da fase | RNF-01, RNF-13 | 2 horas tocando sem falha de áudio nem silêncio entre músicas, com a exceção da RNF-13; o roteiro das 10 músicas e o do chat passam de ponta a ponta, o do chat só no Claude Code; a conferência com o Codex fica para depois da fase 1 (decisão do dono do projeto, 27/12/2026) | Antigravity | Todas |

**Foi para a fase 2 (decisão do dono do projeto, 21/12/2026):** F1-20, os 👍 e 👎 de quem usa o app, com a memória do que funcionou. Se uma escolha da Sala não agradar, a pessoa muda à mão.

**Depois do MVP (decisão do dono do projeto, 24/12/2026; ordem entre 3B e 3A definida em 25/12/2026):** primeiro os stems e a sugestão de mashups (fase 3B), depois o Estúdio (fase 3A), e então a Sala com ouvintes (RF-41, fase 1C). Os ouvintes sugerem músicas e votam pelo celular, e o criador aceita ou recusa. Nenhuma tarefa da fase 1 muda por causa dela.

**Foram para a fase 3A:** F1-9 (exportação), F1-11 (linha do tempo editável), F1-12 (mixer e efeitos na interface), o resto de F1-6 (loop, metrônomo, compasso), de F1-7 (pan, mudo, solo, barramentos, medidores) e de F1-8 (compressor, reverb). A prova de 32 faixas com 4 efeitos (RNF-03), que estava na F1-13, também vai, porque é do Estúdio. A correção à mão de BPM, primeiro tempo e tom fica para a fase 2. O que já existe no modelo e nos comandos continua lá.

**Issues soltas:** a #57 entra com a F1-6. A #40 (muitas faixas no mesmo arquivo) vai para a fase 3A, porque a Sala toca no máximo duas músicas juntas. A #45 (rascunho da IA, do [ADR 0005](adr/0005-pedido-da-ia-em-rascunho.md), para o projeto parado) e a #46 (descrever efeitos e comandos no contrato) vêm antes da F1-22; a F1-24 estende o rascunho para a música tocando. A #44 e a #52 vêm antes da F1-10.

**Músicas do teste de risco.** São do próprio dono do projeto e ficam só no PC dele. O repositório recebe os números, sem arquivos, nomes de músicas nem trechos.

## Ordem

1. Fase 0. *Feita em 2026-12-19: Tracktion com correções nossas.*
2. F1-4 e F1-5, em andamento.
3. F1-15 e F1-6. **Ponto de decisão:** o dono do projeto ouve os cliques sobre a batida e escolhe a biblioteca.
4. F1-27. **Ponto de decisão:** o dono do projeto ouve a primeira versão no app, com duas músicas dele.
5. F1-16, F1-17, F1-7 e F1-8. F1-21 e F1-23 podem entrar antes, se houver vaga no limite de três tarefas de código e sem atrasar a F1-27.
6. F1-18. **Ponto de decisão:** o dono do projeto ouve duas músicas dele emendadas.
7. F1-19, F1-26 e F1-10. **Ponto de decisão:** o dono do projeto usa a Sala com 10 músicas. Fim da 1A.
8. #45, #46, F1-22, F1-24 e F1-25, com a F1-23 já pronta.
9. F1-13. **Ponto de decisão:** o dono do projeto muda a mixagem pelo chat, com a música tocando, e encerra a fase 1.

No máximo três tarefas em paralelo, nunca na mesma área do código.

## O que o dono do projeto confere à mão

- O som: se a batida está certa, se as viradas soam naturais e se a velocidade ajustada não estraga a música.
- Se a ordem das músicas faz sentido.
- Se a IA entende os pedidos e se a mudança soa como ele pediu.
- Se um iniciante entende a tela sem explicação.
- A latência com o equipamento de áudio que ele usa.
