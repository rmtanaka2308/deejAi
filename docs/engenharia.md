# deejAi: documento de engenharia

Dec 19, 2026

## Visão geral

Um app de DJ com IA para iniciantes. Você joga as suas músicas e ele mixa na batida; assume o comando quando quiser; e, com calma, corta e remonta. Em qualquer modo, você pode pedir em texto e a IA aplica a mudança. Os três jeitos de usar mexem no mesmo projeto.

| Modo | Quem comanda | O que a pessoa faz |
| --- | --- | --- |
| **Sala** | O app | Coloca músicas e ouve a mixagem automática. Com amigos conectados, eles sugerem músicas e votam |
| **Ao vivo** | A pessoa, com ajuda do app | Mixa na hora em dois decks, com loops, pontos marcados e efeitos |
| **Estúdio** | A pessoa, sem pressa | Monta um set, corta, faz mashup e ajusta transições |

**O chat com a IA está nos três.** É o “Cursor da música”: a pessoa pede, a IA muda a mixagem aberta e tudo pode ser desfeito. Os três usam a mesma biblioteca, a mesma análise de batida e as mesmas transições. A pessoa pode assumir no meio da Sala, devolver o comando e depois abrir no Estúdio o que tocou.

- **Tipo:** projeto pessoal, sem fins lucrativos, desenvolvido por vibe coding (agentes de IA escrevem o código).
- **Público:** quem nunca mixou. O app acerta a batida sozinho e explica o que faz.
- **Diferencial:** pedir em texto enquanto a música toca, passar de um modo para o outro na mesma mixagem, e uma Sala que aprende o que funciona com o grupo.

**Objetivos**

1. Mixar sozinho as músicas da pessoa, na batida e em uma boa ordem.
2. Mudar a mixagem por texto em qualquer modo, com desfazer igual ao da edição manual.
3. Deixar um iniciante mixar ao vivo sem errar feio.
4. Estúdio para montar, cortar e fazer mashup. Tudo continua usável à mão, sem IA.
5. IA usando a assinatura que o usuário já tem (Claude Code ou Codex), sem chave de API. O OpenRouter é a única exceção, opcional e limitada a modelos gratuitos com ferramentas.
6. Sala com amigos: votos, gosto em comum e memória do que funcionou.

**Fora de escopo**

- Tocar ou baixar áudio do Spotify. O Spotify serve só para ler gosto e importar playlists.
- Publicar, hospedar ou distribuir músicas de terceiros.
- Gerar música com modelos de IA (o app edita áudio que o usuário já tem).
- Versão web ou mobile nesta primeira fase.

## Decisões já tomadas

Este arquivo, no repositório, é a versão oficial do documento; toda mudança entra por pull request. Estas decisões foram fechadas pelo dono do projeto em dezembro de 2026 e valem como requisito. O que vier marcado como **sugestão** no resto do documento ainda pode mudar.

| Área | Decisão |
| --- | --- |
| Plataforma | App desktop. Motor de áudio em C++ com JUCE 9. Windows primeiro; Linux e macOS depois. |
| Foco | Mais DJ do que editor de música, com três modos: Sala, Ao vivo e Estúdio (20/12/2026). |
| Primeira entrega | A Sala simples é o MVP: a pessoa coloca músicas e o app mixa sozinho (20/12/2026). |
| Chat com a IA | Essencial no projeto todo: está nos modos de DJ e no Estúdio, para aplicar as mudanças pedidas (20/12/2026). |
| Ordem das músicas | Na Sala, o app decide. A pessoa pode arrastar para mudar (20/12/2026). |
| Votos | 👍 e 👎 na Sala, para salvar o que funciona. Só vira aprendizado com votos suficientes, e não se guarda quem votou em quê. O gosto das pessoas também pode ser salvo. Voto que não chega ao mínimo é apagado ao fechar a Sala (20/12/2026). |
| Mudar à mão | Tudo o que a IA muda, a pessoa também muda sem ela. Enquanto mexe, recebe sugestões no estilo de um autocompletar (20/12/2026). |
| Experiência | Simples, para iniciantes. Tema escuro com o clima do Steam (azul-marinho e cinza-azulado), com identidade própria. Controles avançados ficam escondidos até serem pedidos. |
| Repositório | Público, com licença AGPLv3. |
| Processo | Claude planeja, orquestra, revisa e integra com testes e revisão aprovados. Codex e Claude escrevem o C++ central, Antigravity escreve React, TypeScript, CI e o C++ fora da thread de áudio, Codex 6.3 cuida do design. A carga é dividida entre os três. O dono do projeto decide produto, visual, arquitetura, dependências e fim de fase. |
| Estúdio | Multitrack, mixer, efeitos e automação, para montar sets, cortar e fazer mashup. Edição manual e pela IA no mesmo projeto. Instrumentos, piano roll e plugins ficam para o fim. |
| Conta da IA | Claude Code e Codex usam a assinatura já conectada no computador. Para o OpenRouter, o dono do projeto autorizou em 29/12/2026 uma chave pessoal no ambiente, apenas para modelos gratuitos. |
| Como a IA edita | O estúdio expõe suas funções (cortar, mover, efeitos, volume e o resto) como ferramentas via MCP. |
| Emendar trechos | Detecta BPM, batidas, tom e blocos de 8, 16 ou 32 batidas. Ajusta o tempo sem mudar o tom e avisa se os tons combinam. Uso por arrastar ou por pedido em texto. |
| Entrada de arquivos | Qualquer áudio ou vídeo que o FFmpeg abra. |
| Spotify | Só para importar playlists e ler gosto. Nunca como fonte de áudio. |
| Modo sala: papéis | O **criador** põe, remove e muda a ordem das músicas. Os **ouvintes** sugerem músicas e votam. Uma sugestão só entra na fila se o criador aceitar. Vem depois dos stems e do Estúdio, em uma versão simples e sem Spotify (24/12/2026; ordem entre 3B e 3A definida em 25/12/2026). |
| Modo sala: gosto | Cada pessoa conecta o Spotify e o app lê as músicas e artistas mais ouvidos. |
| Modo sala: gêneros | MusicBrainz como base. |
| Modo sala: votação | Mais votos vence. Empate segue a ordem de chegada (FIFO). |
| Modo sala: música | Do tema vencedor, que todos ou a maioria tenham em comum, tocada da biblioteca de arquivos de quem hospeda. |
| Modo sala: DJ | O app por padrão, escolhendo o ponto de troca. Só o criador pode assumir como DJ (23/12/2026; antes, qualquer pessoa da sala podia). |

## Requisitos funcionais

Cada requisito tem um código (RF-xx) para que agentes de código e tarefas possam citá-lo. Os códigos não mudam. A fase indica quando ele entra (ver Fases e MVP).

| Código | Requisito | Fase |
| --- | --- | --- |
| RF-01 | Criar, abrir, salvar e salvar como um projeto (pasta com arquivo de projeto e mídias). | 1 |
| RF-02 | Importar qualquer áudio ou vídeo que o FFmpeg abra; do vídeo, extrair só o áudio. | 1 |
| RF-03 | Linha do tempo multitrack com clipes de áudio: mover, cortar, dividir, duplicar, apagar, aparar bordas, fade de entrada e saída. Na fase 1, só no motor, porque a Sala monta a mixagem com clipes. A tela é da 3A. | 1 e 3A |
| RF-04 | Transporte. Fase 1: tocar, pausar e parar. Fase 3A: loop de região, metrônomo, BPM e compasso do projeto, grade e snap por batida. | 1 e 3A |
| RF-05 | Mixer. Fase 1: volume por canal, master e igualar o volume das músicas. Fase 3A: pan, mudo, solo, barramentos (bus) e medidores de pico e RMS. | 1 e 3A |
| RF-06 | Efeitos por canal em cadeia. Fase 1: EQ, e limitador no master. Fase 2: filtro passa-alta e passa-baixa, e delay. Fase 3A: compressor e reverb. | 1, 2 e 3A |
| RF-07 | Desfazer e refazer ilimitados na sessão, iguais para ações manuais e da IA. Com a música tocando, fica de fora a edição que já tocou ou que toca em menos de 2 s, e as mais antigas que ela. Parar a música libera todas ([ADR 0009](adr/0009-transicao-entre-musicas.md)). | 1 |
| RF-08 | Exportar o projeto ou uma região para WAV, FLAC e MP3. | 3A |
| RF-09 | Chat com a IA nos três modos, mostrando o que ela vai fazer e o que fez. Entra na Sala (1B), no Ao vivo (2) e no Estúdio (3A). | 1B, 2 e 3A |
| RF-10 | Toda ação que a pessoa faz em um modo está disponível como ferramenta MCP, com os mesmos parâmetros e validações. Cada fase entrega as ferramentas do que ela cria. | 1B em diante |
| RF-11 | Escolher Claude Code, Codex ou OpenRouter. Verificar a instalação e o login dos programas locais ou a chave pessoal do OpenRouter, e orientar a configuração quando necessário. | 1B |
| RF-12 | Modo de aprovação: a IA propõe as mudanças, o usuário aceita ou rejeita; ou aplica direto. As mudanças da IA ficam agrupadas em um passo de desfazer por pedido. | 1B |
| RF-13 | Automação de parâmetros (volume, pan, qualquer parâmetro de efeito). Fase 1: volume e EQ no motor. Nas transições, o volume usa os fades dos clipes, e a curva fica para o EQ e para a Subida ([ADR 0009](adr/0009-transicao-entre-musicas.md)). Fase 3A: curvas editáveis na linha do tempo. | 1 e 3A |
| RF-14 | Piano roll e instrumentos MIDI simples (sampler e sintetizador básico). | 5 |
| RF-15 | Suporte a plugins VST3 (e AU no macOS) de terceiros. | 5 |
| RF-16 | Analisar cada música importada e guardar em cache. Fase 1: BPM, grade de batidas, downbeats, tom, energia, e blocos de 8, 16 e 32 batidas. Fase 3A: seções com nome (intro, verso, refrão). | 1 e 3A |
| RF-17 | Fase 1: ajustar o tempo de uma música sem mudar o tom (time-stretch). Fase 3A: mudar o tom sem mudar o tempo (pitch-shift). | 1 e 3A |
| RF-18 | Indicar se dois trechos combinam em tom pela roda de Camelot (fase 1) e sugerir transposição (fase 3A). | 1 e 3A |
| RF-19 | Emendar trechos: arrastar um trecho até o outro e o app alinha batidas e blocos; ou pedir em texto, “emenda o refrão da A no verso da B”. | 3A |
| RF-20 | Tipos de transição. Fase 1: corte seco, crossfade, troca de graves (EQ) e, entre velocidades distantes, Subida. Fase 2: filtro. Fase 3B: troca por stems. | 1, 2 e 3B |
| RF-21 | Separar uma faixa em stems (voz, bateria, baixo, outros). | 3B |
| RF-22 | Conectar o Spotify, importar playlists e casar cada faixa com arquivos da biblioteca local. | 4 |
| RF-23 | Biblioteca local. Fase 1: adicionar arquivos e pastas, ler título e artista, e guardar a análise. Fase 2: buscar por artista, título, gênero, BPM e tom. | 1 e 2 |
| RF-24 | Modo sala: criar sala, convidar pessoas, cada uma conecta o Spotify. | 4 |
| RF-25 | Modo sala: calcular o gosto em comum (artistas, gêneros) e sugerir temas. | 4 |
| RF-26 | Modo sala: votar em temas; mais votos vence; empate segue a ordem de chegada (FIFO). Um tema sugerido por um ouvinte entra na votação depois que o criador aceita (sugestão). | 4 |
| RF-27 | Modo sala: escolher a próxima música do tema vencedor na biblioteca de quem hospeda e fazer a transição no ponto certo. | 4 |
| RF-28 | Modo sala: o app é o DJ por padrão; só o criador pode assumir pelo modo Ao vivo e devolver. | 4 |
| RF-29 | Referências no chat: a pessoa seleciona um ou mais trechos da música e eles aparecem no chat, onde podem ser ouvidos com um clique e citados no pedido. Com `@`, ela cita outros objetos do projeto (faixa, clipe, efeito, marcador, mídia). Na fase 1B, dá para citar músicas e transições da fila; os trechos da linha do tempo são da 3A. Na 3B, dá para citar a voz ou o instrumental de uma música (“pega o vocal de Y sobre o instrumental de X”), com os stems (RF-21, RF-40). | 1B, 3A e 3B |
| RF-30 | Sala simples: adicionar músicas ou uma pasta e ouvir uma mixagem contínua e automática, com tocar, pausar, “próxima” e a fila à vista. | 1 |
| RF-31 | Ordem automática da fila por velocidade, tom e energia. Os votos entram na fase 2. A pessoa pode arrastar e remover. A música que ela moveu fica onde foi posta, salvo quando liga o DJ automático com IA. | 1 e 2 |
| RF-32 | 👍 e 👎 durante a reprodução, ligados à música ou à transição. Fase 2: só de quem usa o app. Fase 4: também dos ouvintes. | 2 e 4 |
| RF-33 | Lembrar o que funcionou: combinações de músicas e tipos de transição (fase 2); gosto do grupo e, para quem aceitar, gosto da pessoa (fase 4). Ver e apagar o que foi guardado. | 2 e 4 |
| RF-34 | Ao vivo: dois decks com sincronia automática, crossfader, EQ, filtro, loops e pontos marcados. As ações esperam a batida certa, salvo se a pessoa desligar isso. | 2 |
| RF-35 | Ao vivo: mudar a velocidade na hora. | 2 |
| RF-36 | Ao vivo: sugerir a próxima música e o momento da troca, e passar o comando entre o app e a pessoa sem parar o som. | 2 |
| RF-37 | Guardar o que tocou como um projeto normal, que abre no Estúdio. Fase 1: o que a Sala tocou. Fase 2: também o Ao vivo. | 1 e 2 |
| RF-38 | Ao vivo: disparar sons curtos em botões (efeitos, palmas, bateria). | 2 |
| RF-39 | Mudar tudo à mão, sem IA, com sugestões no estilo de um autocompletar: aparecem apagadas no lugar da edição, e a pessoa aceita com uma tecla ou clique, ou ignora. Fase 1: próxima música e transição. Fase 2: loops, pontos e trocas. Fase 3A: cortes e emendas na linha do tempo. | 1, 2 e 3A |
| RF-40 | Sugerir mashups: achar na biblioteca pares em que a voz de uma música cabe sobre a base de outra, explicar o motivo em poucas palavras e tocar uma prévia curta. A pessoa escolhe, troca a base ou a voz e monta à mão ou pelo chat. | 3B |
| RF-41 | Sala com ouvintes: o criador mostra um QR code, e cada ouvinte entra pelo navegador do celular. Ele vê o que toca e a fila, sugere músicas e vota nas sugestões. O criador aceita ou recusa cada uma. Só o criador adiciona, remove e muda a ordem. | 1C |
| RF-42 | Modificar cada transição por partes: predefinição, duração, volume, EQ, filtro, efeitos, loop e alinhamento das batidas, vendo as curvas sobre as ondas das duas músicas e ouvindo ali mesmo (ver “Editor de transição”). | A definir |

## Requisitos não funcionais

O áudio nunca pode falhar por causa da IA, da rede ou da interface: a thread de áudio é isolada e tem prioridade sobre tudo.

| Código | Requisito | Meta |
| --- | --- | --- |
| RNF-01 | Latência de saída com buffer de 256 amostras a 48 kHz | cerca de 5 ms, sem estalos em PC médio. No Windows, medir com WASAPI exclusivo ou ASIO; o modo compartilhado pode ficar acima da meta |
| RNF-02 | Thread de áudio sem alocação de memória, locks ou chamadas de sistema | regra obrigatória, verificada em revisão e, onde o compilador permitir, por RealtimeSanitizer na CI de Linux. As travas internas do Tracktion são a única exceção ([ADR 0003](adr/0003-tracktion-engine.md)) |
| RNF-03 | Projeto de 32 faixas com 4 efeitos cada tocando sem falhas | PC com 8 núcleos e 16 GB de RAM |
| RNF-04 | Sistemas operacionais | Windows primeiro (PC desktop do dono do projeto); Linux e macOS depois |
| RNF-05 | Uma ação da IA via MCP é aplicada e confirmada | menos de 100 ms por ferramenta, sem contar o tempo do modelo. Em operações longas (importar, exportar, analisar, separar stems), o prazo vale para confirmar o início; progresso e conclusão são avisados depois ([ADR 0006](adr/0006-operacoes-longas-como-trabalhos.md)). Nas edições, vale a confirmação no rascunho do pedido ([ADR 0005](adr/0005-pedido-da-ia-em-rascunho.md)) |
| RNF-06 | A IA nunca edita o arquivo de projeto direto no disco | só pelas ferramentas MCP, que validam e passam pelo desfazer |
| RNF-07 | Salvamento seguro | escrita em arquivo temporário e troca atômica; autosave a cada 2 minutos |
| RNF-08 | Análise de faixas fora da thread de áudio, com cache | faixa de 4 min analisada em menos de 30 s (sem stems) |
| RNF-09 | Credenciais | o app não guarda login do Claude Code ou do Codex; tokens do Spotify no cofre do sistema (Secret Service no Linux, Windows Credential Manager, Keychain) |
| RNF-10 | Privacidade no modo sala | só gosto agregado sai do aparelho de cada convidado; nenhum áudio trafega pela rede além da saída de som de quem hospeda. O que fica salvo está só no PC do anfitrião, nunca diz quem votou em quê, e o gosto de uma pessoa só é salvo se ela pedir (ver “Votos e memória”) |
| RNF-11 | Código preparado para agentes | módulos pequenos, testes automáticos por módulo, formatação e tipos conferidos pela CI em todo pull request, com os testes da área rodados no PC pelo autor e pelo revisor; build e testes completos na `develop` depois de integrar, sob demanda, ou no pull request com a etiqueta `com-build`, exceto, na `develop` e com a etiqueta, quando a mudança é só de documentação (ver [AGENTS.md](../AGENTS.md)) |
| RNF-12 | Licenças | toda dependência com licença compatível com a AGPLv3 do projeto; registrar licença de cada uma num arquivo THIRD\_PARTY.md |
| RNF-13 | Sala tocando sem parar | 2 horas seguidas sem falha de áudio nem silêncio entre músicas, mesmo quando o preparo atrasa. Única exceção (sugestão): não sobrou nenhuma música que possa tocar (ver “Sala simples”) |

## Arquitetura geral

O app é um processo C++ com JUCE que guarda o projeto e toca o áudio, mais um processo pequeno em TypeScript que conversa com o Claude Code ou o Codex. Tudo o que muda o projeto, venha da sua mão, da IA ou da sala, passa pelo mesmo barramento de comandos, e por isso tudo pode ser desfeito do mesmo jeito.

*Diagram: A IA, a interface e a sala só mudam o projeto pelo barramento de comandos (arquitetura · app do estúdio, ponte de agentes e serviços externos)*

A IA nunca toca no arquivo do projeto: ela chama ferramentas no Servidor MCP, que viram comandos. O motor de áudio roda isolado na thread de tempo real e nunca lê o modelo direto: a cada mudança, ele recebe por uma estrutura sem lock uma cópia imutável do que precisa tocar. As cópias antigas são liberadas fora da thread de áudio. Com o Tracktion, essa cópia é o projeto interno dele, montado a partir do nosso modelo em um sentido só ([ADR 0003](adr/0003-tracktion-engine.md)).

## Componentes

O app tem um dono único do estado: o Modelo do projeto. Interface, IA e modo sala só mudam o projeto mandando comandos para ele. Bibliotecas marcadas com (sugestão) não foram decididas.

| Componente | Linguagem | Responsabilidade | Bibliotecas |
| --- | --- | --- | --- |
| Motor de áudio | C++ | Grafo de áudio, mixagem, efeitos, transporte, thread em tempo real | Tracktion Engine com correções nossas, sobre o JUCE 9 ([ADR 0003](adr/0003-tracktion-engine.md)) |
| Modelo do projeto | C++ | Estado do projeto (faixas, clipes, mixer, automação), salvar e carregar | JUCE ValueTree (sugestão) |
| Barramento de comandos | C++ | Recebe comandos tipados, valida, aplica no modelo, registra no desfazer | JUCE UndoManager (sugestão), configurado para não descartar passos: por padrão ele apaga os mais antigos, o que violaria o RF-07 |
| Interface | C++ ou React | Linha do tempo, mixer, navegador de arquivos, painel de chat | React dentro do WebView do JUCE (decidido em 19/12/2026) |
| Servidor MCP | C++ | Expõe o barramento de comandos como ferramentas MCP para o agente | Servidor HTTP local em 127.0.0.1 com token (sugestão) |
| Ponte de agentes | TypeScript (Node) | Conecta o agente e repassa eventos ao chat | Claude Code por stream-json, Codex por JSON-RPC e OpenRouter por HTTPS com modelos gratuitos |
| Importador de mídia | C++ | Abre qualquer áudio ou vídeo e converte para PCM interno | FFmpeg (libavformat, libavcodec, libswresample) |
| Analisador | C++ | BPM, batidas, downbeats, tom, blocos, seções | Beat This! e libkeyfinder ([ADR 0008](adr/0008-analise-beat-this-e-libkeyfinder.md)) |
| Separador de stems | Python ou ONNX | Voz, bateria, baixo, outros | Demucs (decidido pelo dono do projeto em 21/12/2026), rodando como processo separado |
| Time-stretch e pitch | C++ | Mudar tempo sem mudar tom e vice-versa | Signalsmith Stretch, preparado por nós em segundo plano antes de tocar ([ADR 0004](adr/0004-time-stretch-pre-renderizado.md)) |
| Biblioteca local | C++ | Escaneia pastas, lê tags, guarda análise e gêneros | SQLite; TagLib para tags (sugestão) |
| Integração Spotify | C++ ou TypeScript | Login OAuth com PKCE, top artistas e músicas, playlists | Spotify Web API |
| Integração MusicBrainz | C++ ou TypeScript | Gêneros e tags por artista e gravação, casamento por ISRC | MusicBrainz Web Service v2 |
| Servidor da sala | C++ ou TypeScript | Sessão, convidados, votos, fila de temas, escolha da próxima faixa | WebSocket (arquitetura de rede em aberto) |
| Letras | C++ ou TypeScript | Letra com o tempo de cada linha, para citar pela letra e encaixar frases | LRCLIB, opcional (sugestão, fase 3B) |
| DJ automático | C++ | Ordena a fila, escolhe ponto de troca e tipo de transição, e monta a mixagem com comandos do barramento | Usa Analisador e Time-stretch |
| Decks ao vivo | C++ | Tocar duas músicas com controle na hora. Pode precisar de um tocador nosso, fora do Tracktion (a decidir no teste de risco da fase 2) | JUCE; Signalsmith Stretch (sugestão) |
| Memória da sala | C++ | O que os votos confirmaram e o gosto salvo. Contagem incompleta fica só na memória | SQLite, a mesma da biblioteca (sugestão) |

## Formato de dados do projeto

Sugestão: um projeto é uma pasta com um arquivo `projeto.json` legível, as mídias copiadas ou referenciadas e um cache de análise. JSON legível ajuda a depurar. A IA não abre esse arquivo: lê e muda o projeto só pelas ferramentas MCP (RNF-06).

```
MeuProjeto/
  projeto.json        estado completo do projeto
  media/              arquivos importados (cópia ou link)
  stems/              stems gerados
  cache/analise/      análise por arquivo, chave = hash do conteúdo
  backups/            autosaves com data
```

Regras do formato:

- Todo objeto tem um `id` estável (UUID). Ferramentas MCP e desfazer usam esses ids, nunca índices.
- Tempo em **batidas** (número com casas decimais) para posições na linha do tempo, e em **amostras** dentro do arquivo de origem. Assim mudar o BPM não quebra o arranjo.
- Volume em dB, pan de -1 a 1, parâmetros de efeito no valor real (Hz, ms, dB).
- No EQ (`eq3`), o ganho do grave vai de -48 a 24 dB; o do médio e o do agudo, de -24 a 24 dB. O grave desce mais para que o de uma música suma sob o da outra na troca de graves.
- Um clipe guarda em amostras do arquivo original de onde o áudio sai (`sourceOffsetSamples`) e quanto dele usa (`lengthSamples`). Ao mudar o BPM, o início acompanha a batida e o áudio mantém velocidade e duração; podem surgir espaços ou sobreposições.
- O campo opcional `stretch` do clipe guarda a velocidade dele, sem mudar o tom: `speed` diz quantas vezes mais rápido que o original ele toca, de 2/3 a 3/2. Sem o campo, vale 1. O clipe dura `lengthSamples` ÷ `speed`. Só um comando que peça isso muda a velocidade, e dividir o clipe a copia para as duas partes ([ADR 0009](adr/0009-transicao-entre-musicas.md)). O motor toca o clipe com velocidade diferente de 1 a partir de um arquivo já esticado, e sem ele o deixa em silêncio. O app prepara esse arquivo sozinho, em segundo plano.
- Automação é uma curva por parâmetro, na faixa ou no master, no campo opcional `automation`. Cada ponto é `[batida, valor]`. Os pontos ficam em ordem de batida, sem batida repetida. Sem o campo, não há curva. Por enquanto são aceitos `volumeDb` e os ganhos de um EQ do mesmo canal, como `<id do efeito>.lowGainDb`; as frequências do EQ e os barramentos não têm automação. Remover o efeito remove as curvas dele.
- Como ler a curva (sugestão): entre dois pontos ela é uma reta em dB; antes do primeiro ponto e depois do último, vale o valor deles. Ela se soma em dB ao valor fixo, seja o volume do canal ou o ganho do EQ. No volume, -120 dB é silêncio. A curva é presa às batidas da música: mover um clipe não a move.
- O campo opcional `transitions` do projeto guarda a ficha de cada transição: `id`, `type` (`cut`, `fade`, `crossfade` ou `bassSwap`), os clipes que ela liga (`fromClipId` e `toClipId`) e `lengthBeats`, por quantas batidas as duas músicas soam juntas. O motor ignora a ficha, porque o som vem só dos clipes, dos fades e das curvas. Ela existe para a transição poder ser mudada depois ([ADR 0009](adr/0009-transicao-entre-musicas.md)). As regras estão em [contract/README.md](../contract/README.md#ficha-da-transição).
- O campo opcional `mashup` da mídia guarda a receita de um mashup feito pelo app: as duas músicas, o trecho de cada uma em amostras, a velocidade e o tom da voz, o volume de cada parte e se ele foi feito para tocar entre as duas (`bridge`). O som está todo no arquivo, então ele toca sem a receita. É dela que saem os pontos em que a música anterior sai e a seguinte entra, quando ele liga as duas ([ADR 0016](adr/0016-musica-com-partes-separadas.md)).
- O booleano opcional `queueShuffle` guarda o modo aleatório da Sala (RF-30, RF-31). Só é gravado quando ligado. Projetos sem o campo abrem com o modo desligado. O comando `set_queue_shuffle` recebe `enabled` e grava o modo. A Sala pode agrupar esse comando com os movimentos da fila em um passo de desfazer.
- O campo opcional `queue` do projeto guarda a fila da Sala, na ordem em que as músicas tocam: `id`, `fileName` (só o nome, nunca a pasta), `fixed` e, quando existirem, `mediaId`, `clipId`, `chosenTransition` e `replacesEntryId`. A música entra na fila antes de o arquivo ser lido ([ADR 0010](adr/0010-fila-da-sala.md)). `chosenTransition` é a transição que a pessoa escolheu entre esta música e a anterior: `type`, `beats` e `previousEntryId`. Ela só vale enquanto as duas são vizinhas ([ADR 0013](adr/0013-escolha-de-transicao.md)). `replacesEntryId` diz qual entrada, já tocada, voltou para a fila como esta ([ADR 0014](adr/0014-musica-recolocada-na-fila.md)). As regras estão em [contract/README.md](../contract/README.md#fila-da-sala-no-projeto).
- Campo `formatVersion` com migração automática entre versões.
- A análise automática (BPM, batidas, tom) fica no cache, não no projeto, e é refeita se o arquivo mudar. As correções feitas à mão ficam no projeto, junto da mídia, passam pelo desfazer e têm prioridade sobre o cache.

O exemplo abaixo mostra um projeto completo, com campos que ainda não existem, e usa ids curtos só para facilitar a leitura; no arquivo real, todo id é um UUID.

```json
{
  "formatVersion": 1,
  "id": "7b1e…",
  "name": "Mashup de sábado",
  "sampleRate": 48000,
  "tempo": { "bpm": 124.0, "timeSignature": [4, 4] },
  "media": [
    { "id": "m1", "path": "media/faixa-a.flac", "hash": "sha256:…", "durationSamples": 11520000 }
  ],
  "tracks": [
    {
      "id": "t1", "name": "Faixa A", "type": "audio",
      "mixer": { "volumeDb": -3.0, "pan": 0.0, "mute": false, "solo": false, "output": "master" },
      "effects": [ { "id": "fx1", "type": "eq3", "params": { "lowGainDb": -6.0 } } ],
      "clips": [
        {
          "id": "c1", "mediaId": "m1",
          "startBeat": 0.0, "lengthSamples": 1536000, "sourceOffsetSamples": 960000,
          "stretch": { "speed": 1.033333333 },
          "pitchSemitones": 0, "fadeInBeats": 0.0, "fadeOutBeats": 4.0
        }
      ],
      "automation": [ { "param": "fx1.lowGainDb", "points": [[60.0, 0.0], [64.0, -24.0]] } ]
    }
  ],
  "buses": [],
  "master": { "volumeDb": 0.0, "effects": [ { "id": "lim", "type": "limiter", "params": { "ceilingDb": -1.0 } } ] },
  "markers": [ { "id": "k1", "beat": 64.0, "label": "Troca para a Faixa B" } ]
}
```

## Integração com a IA via MCP

O app inicia o Claude Code ou o Codex já instalado no PC, com a conta conectada pelo próprio usuário. Para o OpenRouter, a ponte faz as requisições HTTPS diretamente. Os três usam o servidor MCP local do estúdio e seguem as mesmas regras de edição e desfazer.

**Como cada agente é iniciado**

| Agente | Como a ponte conversa | Login | Como recebe as ferramentas |
| --- | --- | --- | --- |
| OpenRouter | API de chat por HTTPS, somente com modelos gratuitos | Chave pessoal em `OPENROUTER_API_KEY` no ambiente da ponte | A ponte anuncia só as ferramentas locais, valida os nomes e executa as chamadas pelo MCP. Envia ao modelo os resultados de texto. Veja o [ADR 0018](adr/0018-openrouter.md). |
| Claude Code | Binário `claude` oficial, sem modificação, em modo stream-json; ou Claude Agent SDK em TypeScript, que é o que o T3 Code usa | `claude auth login`, feito pelo usuário no fluxo da Anthropic | Arquivo de configuração MCP passado na inicialização, apontando para o servidor local do estúdio. O token não vai no arquivo: o processo do agente o recebe por variável de ambiente |
| Codex | `codex app-server`: JSON-RPC 2.0 por stdio, uma mensagem JSON por linha ([documentação](https://learn.chatgpt.com/docs/app-server)) | `codex login` ou “Sign in with ChatGPT” | A ponte lê a lista no servidor MCP do estúdio e a entrega em `thread/start` (`dynamicTools`). O Codex pede cada uso à ponte (`item/tool/call`), que chama o servidor. Ele não recebe o endereço nem o token do estúdio |

No Codex, a ponte usa `initialize`, `thread/start` e `turn/start` para mandar o pedido, `turn/interrupt` para parar, e recebe `item/agentMessage/delta`, `item/started`, `item/completed` e `turn/completed` para mostrar o progresso no chat.

A conversa do Codex começa com `isolatedDynamicTools`, que deixa de fora as instruções, os servidores MCP e todas as ferramentas próprias dele. É uma opção experimental, conferida no Codex 0.180.0. A resposta confirma quando ela foi aplicada; sem essa confirmação, a ponte não abre a conversa e pede para atualizar o Codex. Limite conhecido: os hooks impostos por quem administra o computador continuam rodando.

Quando a IA não consegue responder, a ponte tira a causa dos campos próprios de cada programa: `error`, `api_error_status`, `terminal_reason` e `rate_limit_event` no Claude Code, `codexErrorInfo` e `account/rateLimits/updated` no Codex. O texto deles só é lido quando não há campo nenhum, e nunca chega ao app, porque pode levar conta ou caminho do computador. Causa que a ponte não conhece aparece como não reconhecida. Além de `error`, há dois eventos que não encerram a resposta: `retrying`, quando o programa vai tentar de novo sozinho, e `usage_warning`, quando o limite do plano está perto do fim (só o Claude Code avisa). A hora em que o limite volta vai em `resetsAt`, em UTC, só quando o programa informa. Sem internet, o Codex tenta para sempre e não falha: `retrying` é o único aviso.

**Regras de uso das assinaturas (verificado em 19/12/2026)**

- A Anthropic permite que o usuário entre com a própria assinatura no binário oficial do Claude Code, sem modificação. O app não pode coletar, guardar ou repassar tokens de login do Claude ([termos do Claude Code](https://code.claude.com/docs/en/legal-and-compliance)).
- Os termos também dizem que quem constrói produtos com o Agent SDK deve usar chave de API. Como o projeto é pessoal e roda a conta do próprio dono do projeto, a opção mais segura é chamar o binário `claude` direto (sugestão; ver Decisões em aberto).
- O uso pelo app gasta o limite normal da assinatura. O crédito mensal separado para uso programático, anunciado para junho de 2026, foi suspenso: com login de assinatura, `claude -p`, SDK e apps de terceiros continuam no limite do plano ([ajuda da Anthropic](https://support.claude.com/en/articles/15036540-use-the-claude-agent-sdk-with-your-claude-plan), conferida em 24/12/2026). Quando o limite acaba, `/usage` no Claude Code mostra quando ele volta.

**Ferramentas MCP do estúdio (primeira lista, sugestão)**

As ferramentas se dividem em três tipos. As de **edição** são comandos do barramento: validam os parâmetros, aplicam no modelo e entram no desfazer. As de **leitura** e de **sessão** (tocar, salvar, exportar) também validam os parâmetros, mas não entram no desfazer. Toda ferramenta que muda algo devolve o novo estado resumido do objeto.

| Grupo | Ferramentas |
| --- | --- |
| Leitura | `get_project`, `list_tracks`, `get_track`, `get_clip`, `list_media`, `get_analysis`, `get_mix_report` |
| Sala | `get_queue`, `add_to_queue`, `move_in_queue`, `remove_from_queue`, `set_shuffle`, `set_transition`, `suggest_mashups`, `make_mashup`, `cancel_mashup`, `play_previous`, `play_next`, `play_song`. As duas últimas aceitam `change`, opcional: `cut` troca na hora e `transition`, o padrão, toca as duas músicas juntas por um tempo. `add_to_queue` recebe `mediaId`, de uma música do projeto, ou `songId`, de uma que já tocou e volta para a fila. Votar, apagar o que foi aprendido e aceitar sugestões são só da pessoa (sugestão) |
| Arranjo | `import_media`, `set_media_metadata`, `add_track`, `remove_track`, `create_clip`, `move_clip`, `split_clip`, `trim_clip`, `duplicate_clip`, `delete_clip`, `set_clip_fades`, `set_clip_speed` |
| Mixer | `set_volume`, `set_pan`, `set_mute`, `set_solo`, `route_track`, `add_bus` |
| Efeitos | `add_effect`, `remove_effect`, `set_effect_params`, `list_effect_types` |
| Automação | `add_automation_points`, `clear_automation` |
| Tempo e tom | `set_project_tempo`, `set_time_signature`, `sync_clip_to_tempo`, `set_clip_pitch`, `check_key_compatibility` |
| Emendas | `find_sections`, `splice`, `create_transition`, `separate_stems` (fase 3B) |
| Sessão | `create_project`, `open_project`, `save_project`, `save_project_as`, `play`, `play_region`, `pause`, `stop`, `set_loop`, `set_metronome`, `set_snap`, `export`, `undo`, `redo` |

`sync_clip_to_tempo` não é um comando só: calcula e envia um grupo de comandos, que desfaz de uma vez ([ADR 0009](adr/0009-transicao-entre-musicas.md)). `set_transition` recebe a música que entra, o tipo e as batidas, e só guarda a escolha no rascunho. A Sala confere se ela cabe, na chamada e de novo ao aplicar, quando monta a mixagem no mesmo passo ([ADR 0013](adr/0013-escolha-de-transicao.md)). Se a troca seguinte começar antes de aplicar e outra música ficar antes da que entra, a escolha passa para esse par novo. A resposta diz o que havia antes (`before`) e se o som muda (`soundChanges`), para a IA não dizer que mudou o que já era igual. `get_queue` mostra a transição de cada próxima música, na ordem que o pedido deixa, e as outras ferramentas não a repetem. Quando uma mudança de ordem ou de transição afeta a velocidade das músicas seguintes, `get_queue` omite as trocas ainda em cálculo. Se a escolha depender delas, `set_transition` pede uma nova tentativa e mantém o rascunho intacto. `set_transition_info` e `remove_transition_info` são comandos que só gravam a ficha da transição e ficam fora da lista de ferramentas. `link_queue_entry` também fica fora: só o app liga uma entrada da fila à mídia e ao clipe dela. `set_chosen_transition`, que guarda a transição escolhida na fila, também não é uma ferramenta: a IA usa `set_transition`.

Na Sala, o que acontece na hora (`play`, `pause`, `play_previous`, `play_next` e `play_song`) espera o pedido entrar no projeto e então roda na ordem em que a IA pediu, até a primeira ação que não puder acontecer. `play_song` também move a música no rascunho, e por isso entra no mesmo passo do pedido ([ADR 0012](adr/0012-pedido-da-ia-com-musica-tocando.md)). `make_mashup` e `cancel_mashup` esperam do mesmo jeito. O preparo leva minutos e segue sozinho depois do pedido: `get_queue` diz em `mashup` como ele está, e a música nova entra em um passo próprio do desfazer. Se a base está em outro lugar da fila, ela vai para depois da voz já no passo do pedido.

A IA não ouve o áudio. Para ela mixar, `get_mix_report` devolve números: loudness (LUFS) por faixa e no master, picos, energia por banda de frequência e conflitos de grave entre faixas (sugestão).

**Referências no chat (RF-29)**

- Um **trecho** é um intervalo em batidas em uma ou mais faixas. Com o chat aberto, selecionar na linha do tempo já cria a referência; com ele recolhido, um botão cita a seleção. Um pedido pode ter várias.
- Cada referência mostra nome, faixa e compassos, e pode ser removida. Clicar em um trecho toca só aquele intervalo, com as faixas selecionadas, sem mudar mudo, solo ou qualquer coisa do projeto.
- `@` abre uma lista com busca dos objetos do projeto: faixas, clipes, efeitos, marcadores e mídias.
- O agente recebe o tipo, o `id` e, nos trechos, o início e o fim em batidas. Nunca recebe só o nome, que pode se repetir.
- A referência aponta para o projeto, não guarda uma cópia do áudio. Se o objeto mudar, ela acompanha; se for apagado, aparece como indisponível, e o app avisa antes de enviar o pedido.
- As referências limitam o pedido: se a IA precisar mexer fora delas, isso aparece destacado na proposta (sugestão).

**Segurança do agente**

- O agente usa apenas as ferramentas do app (RNF-06). A F1-23 testa o isolamento dos dois programas locais. A ponte do OpenRouter recusa chamadas fora da lista anunciada pelo servidor MCP.
- O servidor MCP escuta só em 127.0.0.1, com um token gerado a cada sessão.
- O Node e a ponte vão na pasta do app, em `node/` e `bridge/`, e o app só usa esses. Quem instala não precisa ter o Node. A versão é fixa e conferida por hash na compilação, e a ponte vai em TypeScript, que o Node roda direto.
- Quando o app para a ponte, quando ela cai e quando o app cai, o agente e o que ele iniciou terminam junto. No Windows quem garante é o sistema (Job Object). No Linux é o grupo de processos da ponte, com dois limites: o app e a ponte caírem no mesmo instante, e um processo que mude de grupo por conta própria.
- Cada pedido no chat trabalha em um rascunho do projeto e entra no fim como um grupo no desfazer, com o nome do pedido, para desfazer tudo de uma vez ([ADR 0005](adr/0005-pedido-da-ia-em-rascunho.md)).

## Análise e transições

Vale para os três modos. Na Sala o app faz a emenda sozinho, no Ao vivo ele ajuda, e no Estúdio a pessoa arrasta ou pede. Uma emenda boa precisa de três coisas: mesmo tempo, troca no começo de um bloco e tons que combinem. O app calcula as três na importação e as usa tanto no arrastar quanto no pedido em texto. Referências de comportamento: djay, DJ.Studio, Rekordbox e Serato.

**Análise de cada faixa (RF-16)**

1. Decodificar com FFmpeg para mono 44,1 kHz só para análise.
2. Detectar BPM e a grade de batidas, aceitando pequenas variações de tempo.
3. Detectar downbeats (o primeiro tempo de cada compasso).
4. Agrupar compassos em blocos de 8, 16 e 32 batidas a partir do primeiro downbeat forte.
5. Detectar o tom (ex.: Lá menor) e converter para a notação Camelot (ex.: 8A).
6. Medir a energia ao longo da música. Na fase 3A, segmentar em seções (intro, verso, refrão, ponte, fim) por mudança de energia e repetição.
7. Guardar tudo no cache com a confiança de cada valor; o usuário pode corrigir BPM, primeiro tempo e tom à mão, e a correção fica no projeto. A tela para corrigir é da fase 2.

**Compatibilidade de tom (RF-18)**

Pela roda de Camelot, combinam: o mesmo número e letra, um número acima ou abaixo com a mesma letra, e a troca A e B no mesmo número (relativa maior ou menor). Fora disso o app avisa e sugere transpor um dos trechos em semitons, com pitch-shift sem mudar o tempo.

**Fluxo da emenda (RF-19)**

1. O usuário arrasta o trecho B até perto do fim do trecho A, ou pede em texto.
2. O app ajusta o tempo de B ao BPM do projeto sem mudar o tom.
3. Encaixa o início de um bloco de B no início de um bloco de A (snap por bloco, não só por batida).
4. Mostra o aviso de tom e a sugestão de transposição, se houver.
5. Cria a transição escolhida (padrão em aberto) com marcadores editáveis.

**Tipos de transição (RF-20)**

| Tipo | O que faz | Duração típica |
| --- | --- | --- |
| Corte seco | Troca no primeiro tempo do bloco | 0 batidas |
| Crossfade | Abaixa A e sobe B ao mesmo tempo | 8 a 16 batidas |
| Subida (nome provisório) | Entre velocidades distantes: A some no fim de um bloco enquanto B sobe, cada uma na sua velocidade, com um grave só de cada vez | 4 batidas juntas, cerca de 3 s no total |
| Troca de graves | Corta os graves de B, sobe B, e na troca tira os graves de A e devolve os de B | 16 a 32 batidas |
| Filtro | Passa-alta em A subindo até sumir enquanto B entra | 8 a 16 batidas |
| Troca por stems | Entra a bateria de B, depois baixo, depois voz, enquanto A sai na ordem inversa | 16 a 32 batidas |

**Editor de transição (RF-42)**

O dono do projeto pediu em 29/12/2026, a partir da tela de um app de celular, que as transições possam ser modificadas assim. A entrega é iterativa. Os nomes entre aspas são os da tela de referência, que mostra só uma opção de cada parte; a lista completa e os textos em português estão em aberto.

| Parte | O que a pessoa muda | Na referência |
| --- | --- | --- |
| Predefinição | Preenche as outras partes de uma vez | “Auto” (escolhida), “Fade”, “Rise”, “Blend” e outras fora da tela |
| Duração | Quantos compassos as duas músicas soam juntas | “8 bars” (32 batidas em 4/4) |
| Volume | Como uma sai e a outra entra | “Cut in fade out”: B entra de uma vez e A some aos poucos |
| EQ | Quando os graves passam de uma para a outra | “Center bass swap”: a troca é no meio |
| Filtro | Filtro ao longo da passagem | “High pass filter in”: passa-alta em B, que se abre até o meio |
| Efeitos | Efeito durante a passagem | “None” |
| Loop | Repetição de um trecho durante a passagem | “None” |
| Alinhar batidas | Liga ou desliga | Ligado |

- **Desenho:** as ondas das duas músicas, uma em cima da outra, com a área da passagem destacada, a grade de compassos, a posição que toca e as curvas de volume, EQ e filtro por cima, cada uma na cor da sua linha na lista.
- **Ouvir e salvar:** um botão toca e para a passagem no próprio editor. Salvar só fica disponível quando algo mudou, e Fechar sai sem salvar.
- **O que falta decidir na técnica:** hoje o projeto guarda só o tipo e as batidas ([ADR 0009](adr/0009-transicao-entre-musicas.md) e [ADR 0013](adr/0013-escolha-de-transicao.md)). Guardar cada parte muda o formato salvo e pede um ADR novo.

**Quando a análise não tem certeza.** A confiança de cada valor decide o que o app arrisca. Com batida duvidosa, a Sala não sobrepõe as músicas: usa uma troca curta, sem tentar alinhar. Música sem batida marcada, ou que muda de velocidade, entra nesse caso.

**Velocidades diferentes (sugestão, a ajustar ouvindo)**

- Músicas com até 6% de diferença tocam na mesma velocidade, esticadas antes de tocar ([ADR 0004](adr/0004-time-stretch-pre-renderizado.md)).
- Metade e dobro contam como iguais: 70 e 140 BPM combinam.
- Acima disso, a Sala usa a Subida: uma música some enquanto a outra sobe, cada uma na sua velocidade, e a Sala segue na velocidade da próxima. A passagem dura cerca de 3 s (decisão do dono do projeto, 23/12/2026; a receita está no [ADR 0009](adr/0009-transicao-entre-musicas.md)).

**Bibliotecas** (análise, time-stretch e separação em stems decididos; letras ainda são sugestão)

- **Beat This!:** batidas e primeiro tempo, de onde sai o BPM. Modelo treinado, executado em C++ com o ONNX Runtime. Código e pesos MIT.
- **libkeyfinder:** tom. C++, licença GPL-3.0-or-later, com FFTW. Escolhas e motivos no [ADR 0008](adr/0008-analise-beat-this-e-libkeyfinder.md).
- **Signalsmith Stretch:** time-stretch e pitch-shift (MIT). Alternativa a reavaliar se o som não agradar com música de verdade: Rubber Band Library (GPL).
- **Demucs:** separação em 4 stems, decidida pelo dono do projeto em 21/12/2026 para a fase 3B. Melhor que o Spleeter, que está parado desde 2021, preso ao TensorFlow 2.12, e só separa bem voz e acompanhamento. Lento em CPU; vale rodar em segundo plano e guardar o resultado na pasta `stems/`. A versão e a linha no THIRD_PARTY.md entram com o código.

**Letras (fase 3B, sugestão)**

Servem para citar pela letra no chat (“o trecho que fala X”) e para encaixar as frases de um mashup (RF-40). O app não transcreve a voz: a transcrição (Whisper) errava muito em voz cantada num projeto anterior do dono do projeto e pesa demais para rodar no PC (decisão do dono do projeto, 21/12/2026).

1. **LRCLIB:** banco aberto de letras com o tempo de cada linha, buscado por título, artista e duração. O tempo de cada linha vira posição em batidas pela grade da análise. É opcional e pede aviso, porque precisa de internet e envia título e artista para fora.
2. **Sem letra, sem citar pela letra:** sem internet ou quando o LRCLIB não acha a música, a pessoa cita o trecho pela linha do tempo, como em qualquer música.
3. **Onde tem voz não depende da letra:** sai do volume do stem de voz, que é mais simples e mais confiável que transcrever.

**Sugestão de mashup (RF-40, sugestão a ajustar ouvindo)**

O app calcula as sugestões sozinho, sem Claude nem Codex, como as outras sugestões (RF-39). A IA só pede, escolhe entre elas e explica no chat.

1. **Pré-seleção com a análise que já existe:** velocidade parecida (metade e dobro contam como iguais) e tom que combina pela roda de Camelot ou que passa a combinar mudando até 2 semitons.
2. **Conferência com stems, só nos melhores pares**, porque separar é lento: a música da voz tem voz clara e contínua; a da base tem trechos longos sem voz; as frases das duas têm o mesmo tamanho em blocos de 16 ou 32 batidas.
3. **Lista com nota e motivo**, por exemplo “voz de X sobre a base de Y: velocidade quase igual, tom combina subindo 1 semitom”, com uma prévia de 20 a 30 s preparada antes de tocar.

Na Sala, o mashup toca sempre entre as duas músicas, no lugar da transição: a voz da primeira continua sobre a base da segunda, que depois segue de onde a base parou. Se a base não vem logo depois da voz, ela vai para lá, com desfazer (decisões do dono do projeto em 28 e 31/12/2026, no [ADR 0016](adr/0016-musica-com-partes-separadas.md)). A pessoa pode escolher, na letra sincronizada, onde a voz termina, e pedir um mashup mais curto. As sugestões mostram primeiro os pares vizinhos em que ele cabe, começando pelos que não mudam o tom da voz. Um par que já tem um mashup na fila não é sugerido, e um mashup não entra em outro.

Quando os votos chegarem (RF-33, fase 2), eles podem guardar os mashups que funcionaram, como farão com as combinações de músicas.

## Sala simples (MVP)

A pessoa arrasta músicas ou uma pasta, aperta tocar e ouve uma mixagem contínua. Tocar não depende de rede, de conta nem da IA. O chat entra por cima disso, na segunda metade da fase 1.

**Ordem da fila (RF-31).** O app escolhe a próxima música olhando, nesta ordem (pesos a ajustar ouvindo):

1. Velocidade parecida com a atual.
2. Tom que combina (Camelot).
3. Energia: começa mais leve, sobe e evita quedas bruscas.
4. Votos anteriores, a partir da fase 2: favorece combinações com 👍 e evita as com 👎.

O mesmo artista pode tocar em seguida: às vezes é esse o clima que está bom (decisão do dono do projeto, 21/12/2026). Quando os votos chegarem, o app varia mais o artista e o estilo se vierem 👎 ou se passar um tempo sem nenhum voto (sugestão).

Na Sala, a música que a pessoa arrasta fica onde ela pôs, e o app reorganiza só as outras. Com o DJ automático com IA ligado, o DJ pode reorganizar toda a fila futura e trocar transições escolhidas à mão, mesmo que a fila já tenha sido organizada antes. O aleatório mantém sua própria ordem. Reordenar não mexe no que já tocou, no que está tocando nem em uma transição que já começou.

O DJ automático mostra o plano de mashups de todos os lotes, inclusive os preparados localmente. A pessoa vê o total previsto, quantos faltam, a voz, a base e a situação de cada dupla. O plano acompanha as mudanças na fila e distingue o que está previsto do que já ficou pronto (decisão do dono do projeto, 30/12/2026).

**Transição (RF-20).** Começa no início de um bloco:

| Situação | O que o app usa |
| --- | --- |
| Batida confiável, velocidade próxima e tons que combinam | Troca de graves |
| Igual, mas os tons não combinam | Transição mais curta |
| Velocidade distante | Subida |
| Batida duvidosa | Troca curta, sem alinhar |

**“Próxima” e tocar uma música da fila.** Cada música da fila pode tocar na hora. Ali e em “Próxima” há duas formas de trocar (decisão do dono do projeto, 24/12/2026):

- **Um clique, corte seco:** a música escolhida toca em menos de 0,1 s, a partir do primeiro som dela e na velocidade original. A que tocava some em poucos milésimos de segundo, só para não estalar.
- **Dois cliques, transição:** a troca começa no próximo compasso, com 8 batidas ou a Subida de 4, mesmo que corte uma frase, porque a espera curta vale mais. Sem ritmo conhecido, ou sem o arquivo na nova velocidade a tempo, é a troca de 3 s.

A música escolhida no meio da fila passa para a frente, e as que estavam antes dela continuam logo depois. Isso é um passo só no desfazer. “Próxima” não mexe na ordem, então não entra no desfazer.

Já a troca automática, no fim da música, continua sem cortar frase, porque começa no início de um bloco.

**A mixagem é um projeto (RF-37).** A Sala monta faixas, clipes e automação com os mesmos comandos do Estúdio, sempre um pouco à frente do que toca. Assim, o que tocou pode ser salvo e aberto depois. O ADR da tarefa F1-18 define como isso convive com o desfazer e com o salvamento automático, e como separar o que já tocou do que só foi preparado.

**Quando a próxima não está pronta (sugestão).** São quatro saídas:

1. **Esperar até o fim da atual.** A troca automática já começa no último bloco, então não há bloco para adiar.
2. **Se a próxima ainda não foi lida,** toca outra que já esteja pronta. A atrasada vem logo depois dela.
3. **Se a próxima foi lida, mas o ajuste de velocidade não ficou pronto,** toca ela mesma, na velocidade original, com troca de 3 s, mesmo que outra esteja pronta (decisão do dono do projeto na #71).
4. **Se nenhuma outra puder tocar,** a atual baixa até o silêncio nos últimos 3 s, com um aviso desde o começo da queda, e o som volta sozinho quando o arquivo chega. Se ele chegar durante a queda, ela continua e a próxima entra por cima. Em música com menos de 6 s, a queda dura metade dela.

Sem nenhuma música sendo lida, a última da fila toca inteira.

O silêncio só é aceito no quarto caso.

**Erros.** Arquivo que não abre sai da fila com um aviso, e a música continua.

**Tela.** O que toca agora, o que vem a seguir, a fila, tocar, pausar, “próxima”, tocar uma música da fila, 👍, 👎 e o chat. Clicar em uma transição abre o tipo e a duração dela, para mudar à mão, e vai abrir também as outras partes do editor de transição (RF-42). Nada de faixas, clipes ou mixer à vista. O desenho precisa da aprovação do dono do projeto.

## Mudar à mão, com sugestões

Vale para os três modos (RF-39). O chat é um caminho a mais, nunca o único: toda mudança que a IA faz também pode ser feita à mão.

Enquanto a pessoa mexe, o app sugere o próximo passo, como um autocompletar:

| Modo | A pessoa faz | O app sugere |
| --- | --- | --- |
| Sala | Vai escolher a próxima música | A que mais combina, com o motivo em poucas palavras: “mesma velocidade, tom combina” |
| Sala | Abre uma transição | O tipo e a duração que encaixam nas duas músicas |
| Ao vivo | Marca o começo de um loop | O fim dele, no tamanho do bloco |
| Estúdio | Corta um trecho | O ponto mais próximo no começo de um bloco |

**De onde vem (decisão do dono do projeto, 20/12/2026).** O próprio app calcula, com a análise das músicas e, a partir da fase 2, os votos. Não usa o agente, a internet nem a assinatura, e por isso aparece na hora: menos de 100 ms (sugestão).

**Aceitar é uma edição comum:** passa pelo barramento e se desfaz com um passo. Nada muda no projeto antes do aceite.

**Como aparece (sugestão)**

- A sugestão aparece apagada, no lugar onde a mudança entraria. `Tab` ou um clique aceita, `Esc` dispensa, e continuar mexendo a ignora.
- É uma por vez, e some se deixar de valer. Dispensada, a mesma sugestão (as mesmas duas músicas, com o mesmo tipo e a mesma duração) não volta enquanto o projeto estiver aberto. Desfazer uma sugestão aceita também a dispensa.
- Dá para desligar.

## Chat com a IA nos três modos

A pessoa pede em texto e a IA aplica a mudança com os mesmos comandos dos botões (RF-09 a RF-12 e RF-29). A ligação com o Claude Code e o Codex está em “Integração com a IA”.

| Modo | Exemplos de pedido |
| --- | --- |
| Sala | “Toca algo mais pesado”, “deixa essa virada mais longa”, “guarda as lentas para o fim” |
| Ao vivo | “O que combina com essa?”, “prepara um loop no refrão do deck B”, “faz a troca por mim” |
| Estúdio | “Emenda o refrão da A no verso da B”, “corta os 8 primeiros compassos” |

**Com a música tocando ([ADR 0012](adr/0012-pedido-da-ia-com-musica-tocando.md))**

- O som nunca espera a IA. Uma resposta leva segundos, então a mudança entra no próximo ponto em que ela couber, e o chat diz quando.
- O que já tocou não muda. Se a transição citada já começou, a IA avisa e oferece valer para a próxima.
- A Sala muda o projeto enquanto a IA trabalha. O [ADR 0005](adr/0005-pedido-da-ia-em-rascunho.md) foi escrito para o projeto parado. Pelo ADR 0012, o que o app faz sozinho não conta como conflito, e em conflito nada entra sem a pessoa escolher. Uma proposta sem resposta vence em 20 a 120 segundos, conforme o tempo que falta para a próxima troca.
- Na Sala e no Ao vivo, o padrão é aplicar direto, com desfazer à mão. No Estúdio, o padrão é propor antes (sugestão). Nos três, a pessoa pode trocar o padrão.
- Cancelar ou recusar descarta as edições que ainda não foram aplicadas. Ações que agem na hora, como tocar ou pular para a próxima, esperam a aplicação do pedido e não são desfeitas. Um trabalho que já passou do ponto sem volta termina, e o chat conta o que ficou (sugestão).

**Sem IA.** Se o agente não está instalado, sem login, sem crédito ou fora do ar, o chat explica e o resto do app funciona igual.

**O que a IA recebe.** Nomes das músicas, análise, fila e transições, que vão para o serviço do agente escolhido. Nunca o áudio, e nunca o perfil de convidados (sugestão). O app avisa isso antes do primeiro pedido.

**Com ouvintes.** Só o criador usa o chat, porque pelo chat também se muda a fila, e ele gasta a assinatura de quem criou a sala.

## Votos e memória

**O que o voto avalia (RF-32, sugestão)**

Os votos ficaram fora do MVP: se uma escolha não agradar, a pessoa muda à mão (decisão do dono do projeto, 21/12/2026). Na fase 2, só quem usa o app vota, para ajustar as transições; os 👍 e 👎 dos ouvintes entram na fase 4. O voto da Sala com ouvintes (1C) é outro: serve só para dizer ao criador quais sugestões o grupo quer.

- Perto de uma troca (do começo dela até 10 segundos depois, sugestão): a transição, isto é, o par de músicas, o tipo e a duração.
- No resto do tempo: a música e o estilo dela.
- No 👎 durante a troca, um toque opcional pergunta “a música ou a virada?”.
- “Próxima” conta como um 👎 fraco, porque às vezes a pessoa só quer mudar.

**Quando vira aprendizado.** Só com votos suficientes (decisão do dono do projeto). Os números são sugestão:

- Com grupo: pelo menos metade das pessoas votou e 70% concordam.
- Sozinho: o mesmo resultado se repetiu em dois momentos diferentes da mesma sessão.
- O que não chegou ao mínimo é apagado ao fechar a Sala (decisão do dono do projeto, 20/12/2026). Até lá, a contagem fica só na memória do app, nunca no disco.
- O que já virou aprendizado continua salvo. Uma sessão que chegar ao mínimo com o resultado contrário o substitui (sugestão).

**Como é usado.** Regras simples, como “evitar este par” ou “repetir esta virada”, sem treinar um modelo. Com muitos 👎 na Sala, o app antecipa a troca para o próximo ponto bom. Um 👎 sozinho não derruba a música.

**O que fica salvo, no PC do anfitrião**

| O quê | Quando | Como |
| --- | --- | --- |
| Combinações e transições | Só com votos suficientes na mesma sessão | Totais de 👍 e 👎, sem nomes |
| Gosto do grupo (fase 4) | Com votos suficientes, sem perguntar (sugestão) | Resumo de estilos, sem nomes |
| Gosto da pessoa (fase 4) | Só se ela tocar em “lembrar de mim” (sugestão) | Apelido e resumo de estilos e artistas. Nunca a lista de votos |

Para contar um voto por pessoa, a sala sabe quem votou enquanto está aberta (sugestão). Isso fica só na memória e some ao fechar. Quem tem perfil salvo pode apagá-lo, e o anfitrião pode apagar tudo.

O gosto salvo vem dos votos no app, não dos dados do Spotify. Antes da fase 4, conferir nas regras do Spotify o que pode ser guardado (decisão 11).

## Ao vivo

Dois decks para mixar na hora, pensados para quem nunca mixou (RF-34 a RF-38).

- A música entra já sincronizada e na batida. Loops, pontos marcados e trocas esperam o tempo certo.
- O app sugere a próxima música e mostra quando trocar, e a pessoa aceita ou ignora (RF-39).
- O chat com a IA prepara trechos, escolhe músicas e faz a troca quando a pessoa pede.
- Controles avançados ficam escondidos até serem pedidos.
- O comando passa do app para a pessoa e volta, sem parar o som.
- O que foi tocado vira um projeto.

É a parte mais difícil do plano. O [ADR 0004](adr/0004-time-stretch-pre-renderizado.md) prepara a velocidade antes de tocar e deixou a mudança na hora para outra decisão. Os testes do Tracktion mediram 32 faixas em uma linha do tempo, não dois decks independentes. Por isso a fase 2 começa com um teste de risco, que leva a escolha ao dono do projeto em um ADR novo. Controladoras físicas de DJ ficam em aberto (decisão 12).

## Sala com ouvintes

Depois dos stems e do Estúdio, em uma versão simples, por QR code e sem Spotify (RF-41).

| O que pode | Criador | Ouvinte |
| --- | --- | --- |
| Pôr, remover e mudar a ordem das músicas | Sim | Não |
| Tocar, pausar, “próxima” e mudar transições | Sim | Não |
| Pedir mudanças pelo chat com a IA | Sim | Não |
| Assumir como DJ (fase 2 em diante) | Sim | Não |
| Ver o que toca e a fila | Sim | Sim |
| Sugerir música e votar nas sugestões | Sim | Sim |
| Aceitar ou recusar uma sugestão | Sim | Não |

O dono do projeto decidiu em 23/12/2026 quem mexe na fila, quem sugere, quem vota e quem aceita. As outras linhas vêm daí e podem mudar (sugestão).

- **Criador** é quem abriu a Sala no PC, com a biblioteca de arquivos e a saída de som. No MVP só existe ele.
- **Sugestão não mexe na fila.** Ela fica em uma lista à parte até o criador decidir. Ao aceitar, a música entra na ordem automática, e a entrada pode ser desfeita como qualquer edição.
- **O papel é conferido no PC do criador**, em cada pedido que chega. Esconder um botão no celular não basta.

Sugestões, a confirmar na tarefa:

- O ouvinte escolhe entre as músicas da biblioteca do criador. Se a música não está lá, ele escreve o nome, e o criador decide se adiciona o arquivo.
- As sugestões mais votadas aparecem primeiro. Cada ouvinte tem um voto por sugestão, e sugerir já conta como o primeiro.
- A página é servida pelo PC do criador na rede local, e o QR code leva um código que vale só enquanto a Sala está aberta.
- O ouvinte entra sem conta, só com um apelido.
- Nada sobre os ouvintes é salvo: apelidos, sugestões e votos somem ao fechar a Sala.
- A Sala continua igual se nenhum ouvinte entrar ou se a rede cair.

## Sala completa

Um grupo entra numa sala, cada pessoa conecta o Spotify, o app acha o gosto em comum e toca da biblioteca de quem hospeda, mudando o tema conforme os votos. A maior limitação hoje vem do Spotify: um app pessoal aceita o dono mais 5 pessoas (ver Integrações externas).

**Papéis**

Os mesmos da “Sala com ouvintes”. Neste documento, anfitrião é o criador, e convidado é o ouvinte.

- **Criador (anfitrião):** roda o estúdio no PC, tem a biblioteca de arquivos, a saída de som e o app registrado no Spotify.
- **Ouvinte (convidado):** entra pelo celular ou PC, conecta o Spotify, sugere músicas e temas, e vota.
- **DJ:** o app por padrão. Só o criador pode assumir, e ele pode devolver para o app.

**Gosto em comum (RF-25)**

1. Para cada pessoa, ler top artistas e top músicas (períodos curto e médio) pela Spotify Web API.
2. Para cada artista, buscar gêneros e tags no MusicBrainz; para cada música, casar pelo ISRC quando houver.
3. Montar o perfil da pessoa: peso por artista e por gênero.
4. Para cada faixa da biblioteca do anfitrião, calcular a nota: fração de pessoas que têm o artista, mais um peso menor para quem tem o gênero.
5. Sugerir como temas os gêneros com mais pessoas em comum e faixas disponíveis na biblioteca.

O perfil montado com os dados do Spotify fica só na memória da sala e some quando ela fecha (RNF-10). O que pode continuar salvo está em “Votos e memória”.

**Fila de temas e votação (RF-26)**

Regra decidida: mais votos vence; empate segue a ordem de chegada (FIFO). Exemplo do dono do projeto: X pede eletrônica e, como ninguém pediu mais nada, a vibe muda para eletrônica. Depois Y pede um tema e Z pede um terceiro. Se ninguém mais votar, Y vem antes de Z; se o tema de Z ganhar votos, ele passa na frente.

- Cada tema na fila guarda: nome, quem sugeriu, hora de chegada e votos.
- Sugerir um tema conta como o primeiro voto nele (sugestão).
- Uma pessoa tem um voto ativo por vez e pode mudar (sugestão).
- Na hora da próxima troca, o vencedor vira o tema atual, sai da fila e os votos dele zeram.
- Fila vazia: o tema atual continua.

```
vencedor = tema com mais votos;
se empate, o que chegou primeiro
```

**Escolha da próxima faixa (RF-27)**

1. Filtrar a biblioteca do anfitrião pelo tema vencedor (gênero ou tag).
2. Ordenar pela nota de gosto em comum: primeiro as que todos têm, depois as que a maioria tem; sem nenhuma, uma faixa do gênero que combine em tom e BPM com a atual.
3. Desempatar por compatibilidade de tom (Camelot) e diferença de BPM.
4. Evitar repetir faixa ou artista tocados recentemente.

**DJ automático (RF-28)**

- Escolhe o ponto de troca no fim de um refrão ou de um bloco de 16 ou 32 batidas, sem cortar no meio de uma frase.
- A troca de tema só acontece no próximo ponto de troca, não no instante do voto.
- Escolhe o tipo de transição conforme a diferença de BPM e tom (padrão em aberto).
- O DJ humano vê a fila, a próxima faixa sugerida e pode trocar faixa, ponto e transição.

## Integrações externas: FFmpeg, Spotify, MusicBrainz

O Spotify mudou muito em 2024 a 2026 e hoje limita apps pessoais a 5 pessoas além do dono, o que define o tamanho máximo do modo sala. Os dados abaixo foram conferidos nas páginas oficiais em 19/12/2026.

**FFmpeg**

- Usado por biblioteca (libavformat, libavcodec, libswresample), não chamando o executável, para abrir qualquer áudio ou vídeo e converter para PCM float 32 bits na taxa do projeto.
- Compilar sem os componentes marcados como não livres (`--enable-nonfree`), que não podem ser redistribuídos. Componentes GPL são aceitos só se a licença for compatível com a AGPLv3: GPLv3 ou “GPLv2 ou posterior”, nunca “somente GPLv2”. Conferir cada componente habilitado.

**Spotify Web API (só metadados, nunca áudio)**

| Ponto | Situação em dezembro de 2026 | Efeito no app |
| --- | --- | --- |
| Nível de acesso | Apps de hobby ficam no nível Personal (antigo Development Mode) ([anúncio de 08/12/2026](https://developer.spotify.com/personal/blog/2026-12-08-updates-to-spotify-for-developers)) | É o nível certo para este projeto |
| Usuários | Dono do app mais até 5 pessoas adicionadas à mão em User Management ([níveis de acesso](https://developer.spotify.com/personal/documentation/web-api/concepts/access-tiers)) | Sala com no máximo 6 contas Spotify; o anfitrião cadastra cada convidado antes |
| Premium | O dono do app precisa de Spotify Premium | O anfitrião precisa de Premium |
| Top artistas e músicas | `GET /me/top/{type}` continua disponível ([changelog de fevereiro de 2026](https://developer.spotify.com/documentation/web-api/references/changes/february-2026)) | Base do gosto em comum |
| Playlists | `/playlists/{id}/tracks` foi trocado por `/playlists/{id}/items`; em dezembro a leitura voltou a valer para playlists acessíveis, não só as do próprio usuário ([changelog de dezembro de 2026](https://developer.spotify.com/documentation/web-api/references/changes/december-2026)) | Importar playlist usa `/items` |
| Removidos em 2024 | Recommendations, Related Artists, Audio Features, Audio Analysis e prévias de 30 s ([anúncio de 27/11/2024](https://developer.spotify.com/blog/2024-11-27-changes-to-the-web-api)) | BPM, tom e energia vêm da análise local, nunca do Spotify |
| Campos de artista | `popularity` e `followers` removidos; o changelog não fala em remover `genres` | Mesmo assim, gêneros vêm do MusicBrainz, como decidido |
| ISRC | `external_ids` das faixas foi mantido (changelog de março de 2026) | Casar faixas do Spotify com arquivos locais e com o MusicBrainz |
| Termos | Novos Developer Terms e Developer Policy valem a partir de 07/01/2027 | Ler antes de publicar qualquer coisa; uso só de metadados reduz o risco |

Login: OAuth com PKCE, redirecionando para um endereço de loopback do próprio app; tokens guardados no cofre do sistema (RNF-09).

No modo sala, o loopback não serve para o celular do convidado: fora dele o Spotify [exige HTTPS no endereço de retorno](https://developer.spotify.com/documentation/web-api/concepts/redirect_uri). A página servida pela rede local vai precisar de uma solução com HTTPS, a decidir antes da fase 4 (decisão 3).

**MusicBrainz**

- Web Service v2 em JSON: busca de artista por nome, gravação por ISRC, com `inc=genres+tags`.
- Limite de 1 pedido por segundo por IP, em média; acima disso o servidor responde 503 ([regras de limite](https://musicbrainz.org/doc/MusicBrainz_API/Rate_Limiting)).
- Todo pedido precisa de um User-Agent com nome do app e um contato (URL ou e-mail).
- Guardar respostas em cache local (SQLite) por artista e por ISRC; a fila de pedidos respeita o limite.
- Antes de a sala abrir, pré-carregar os gêneros dos artistas da biblioteca do anfitrião (sugestão).

## Fases e MVP

O MVP é a **Sala simples com chat**, no fim da fase 1: a pessoa coloca músicas, o app mixa sozinho e ela muda a mixagem por texto. Plano refeito em 20/12/2026, quando o dono do projeto decidiu que o app deve ser mais de DJ. A lista está na ordem em que as fases são feitas, e cada uma só começa quando o critério de saída da anterior passa. Em 24/12/2026, o dono do projeto pôs o Estúdio e os stems (3A e 3B) logo depois do MVP, antes da Sala com ouvintes (1C) e do Ao vivo (2); em 25/12/2026, inverteu a ordem entre os dois: primeiro os stems e a sugestão de mashups (3B), depois o Estúdio (3A). Os números não mudaram, porque issues e outros documentos os citam. O dono do projeto decidiu que o chat é essencial nos três modos; dividir a fase 1 em 1A e 1B, com o chat logo depois de a Sala tocar sozinha, é sugestão.

1. **Fase 0, fundação:** concluída em 19/12/2026.
2. **Fase 1, Sala simples com chat (MVP).** As tarefas estão em [plano-fases-0-e-1.md](plano-fases-0-e-1.md).
   - **1A, tocar sozinho:** RF-01, RF-02, RF-07, RF-30, RF-31, RF-39 e a parte da fase 1 dos outros requisitos, sem votos. Saída: o dono do projeto coloca 10 músicas dele, ouve até o fim e nenhuma transição soa errada.
   - **1B, chat:** RF-09 a RF-12 e RF-29, para a Sala. Saída: com a música tocando, pedir “deixa essa virada mais longa e troca a terceira música por algo mais pesado” no Claude Code, ouvir a mudança sem o som parar e desfazer com um passo. Decisão do dono do projeto (27/12/2026): a saída é só no Claude Code; o Codex, que continua no app e no código, é conferido depois da fase 1.
3. **Fase 3B, stems:** RF-21, a troca por stems e a sugestão de mashups (RF-40). Saída: o app sugere um par, e a voz de uma música toca sobre a batida de outra, no tempo e no tom.
4. **Fase 3A, Estúdio:** RF-08, RF-19, citar trechos no chat e a parte da 3A dos outros requisitos. Saída: abrir uma mixagem da Sala, alongar uma transição, emendar o refrão de uma música no verso de outra à mão e por texto, desfazer, salvar e exportar um WAV igual ao que tocou.
5. **Fase 1C, Sala com ouvintes:** RF-41. Saída: duas pessoas entram pelo celular, sugerem e votam; o criador aceita uma sugestão e recusa outra, e só a aceita entra na fila, sem o som parar.
6. **Fase 2, Ao vivo:** RF-34 a RF-38, mais os votos de quem usa o app (RF-32 e RF-33), com filtro, delay, busca na biblioteca e o chat neste modo. Começa pelo teste de risco da velocidade na hora. Saída: o criador, sem nunca ter mixado, assume no meio da Sala, faz três trocas na batida, pede uma quarta à IA e devolve o comando, sem o som parar.
7. **Fase 4, Sala completa:** RF-22, RF-24 a RF-28, e RF-32 e RF-33 com ouvintes. Saída: 3 pessoas numa sala, votos mudando o tema, o app trocando de música no fim de um bloco, o criador assumindo e devolvendo, e a sala seguinte usando o que o grupo aprovou.
8. **Fase 5, extras:** RF-14 e RF-15. Saída: escrever uma melodia no piano roll, tocá-la com um instrumento e com um plugin VST3, e exportar.

**De onde veio cada fase.** ADRs, relatórios e issues escritos antes de 20/12/2026 citam os números antigos:

| Fase antiga | Onde está agora |
| --- | --- |
| 1, estúdio base | 1 (projeto, importação, reprodução) e 3A (linha do tempo, mixer, exportação) |
| 2, IA editando | 1B, com as ferramentas de cada modo nas fases 2 e 3A |
| 3A, análise e tempo | 1; seções, transposição e curvas editáveis na 3A |
| 3B, emendas, stems e biblioteca | 1 (transições e músicas), 2 (busca), 3A (emendar) e 3B (stems) |
| 3C, MIDI | 5 |
| 4, Spotify e plugins | 4 (Spotify) e 5 (plugins) |
| 5, modo sala | 4; o DJ humano usa o modo Ao vivo, da fase 2 |

Dentro de cada fase, a sugestão é pedir aos agentes uma tarefa por requisito, com teste automático, e só juntar ao código principal com o build e os testes passando.

## Decisões em aberto

Três decisões vieram da conversa (1 a 3); as outras surgiram ao escrever este documento. A coluna Trava diz a fase que depende de cada uma.

| # | Decisão | Opções | Sugestão | Trava |
| --- | --- | --- | --- | --- |
| 1 | Download de músicas | Fora do app, ou dentro | Fora do app: o estúdio só abre arquivos que o usuário já tem. Sugerido na conversa e ainda não confirmado | Fase 1 |
| 2 | Transição padrão | Corte seco ou suave | Decidido em 23/12/2026: troca de graves em 16 batidas quando BPM e tom combinam. Se só o tom não combina, 8 batidas. Com velocidades distantes, a Subida ([ADR 0009](adr/0009-transicao-entre-musicas.md) e “Sala simples”) | Fase 1 |
| 3 | Rede do modo sala | Rede local com página web e QR code; servidor na nuvem; ponto a ponto | Rede local: o PC do anfitrião serve a página da sala, convidados entram pelo celular lendo um QR code. Sem Spotify, a página local basta para a Sala com ouvintes. O login do Spotify pelo celular exige HTTPS, ainda sem solução definida, e só trava a fase 4 | Fase 1C |
| 4 | Limite de 6 contas Spotify | Aceitar; permitir convidado sem Spotify escolhendo artistas à mão; somar Last.fm | Aceitar o limite e deixar convidado sem Spotify escolher 5 artistas à mão | Fase 4 |
| 5 | Tecnologia da interface | JUCE nativo; React dentro do WebView do JUCE 8 | Decidido em 19/12/2026: React no WebView, porque agentes de código escrevem React melhor que UI em JUCE, e o motor continua em C++ | Fase 1 |
| 6 | Como iniciar o Claude Code | Binário `claude` em stream-json; Claude Agent SDK | Binário direto, por ficar mais claro dentro dos termos da Anthropic para uso com assinatura. Com o repositório público isso pesa mais, porque outras pessoas usariam as próprias contas e o SDK pede chave de API | Fase 1B |
| 7 | Duração de um tema | 1 faixa; N faixas; até alguém votar | Continua até haver tema na fila; troca no próximo ponto de troca | Fase 4 |
| 8 | Outros sistemas | Só Windows; Windows e Linux; os três | Decidido: Windows primeiro, porque o desenvolvimento acontece no PC desktop do dono do projeto (substitui a decisão anterior, de Linux primeiro) | Fase 5 |
| 9 | Bibliotecas de análise e stretch | Essentia, madmom, Beat This! ou libkeyfinder; Rubber Band ou Signalsmith Stretch | Análise decidida em 20/12/2026: Beat This! para batida e primeiro tempo e libkeyfinder para o tom ([ADR 0008](adr/0008-analise-beat-this-e-libkeyfinder.md)). Stretch decidido em 19/12/2026: Signalsmith, preparado antes de tocar ([ADR 0004](adr/0004-time-stretch-pre-renderizado.md)) | Fase 1 |
| 10 | Motor de áudio | Próprio sobre o JUCE; Tracktion Engine | Decidido em 19/12/2026: Tracktion com correções nossas ([ADR 0003](adr/0003-tracktion-engine.md)), travado na versão atual ([ADR 0007](adr/0007-tracktion-travado.md)) | Fase 1 |
| 11 | Guardar o gosto das pessoas | Só na sala aberta; salvar só do grupo; salvar também da pessoa | Salvar do grupo quando houver votos suficientes e da pessoa só com “lembrar de mim”, a partir dos votos no app. Conferir antes as regras do Spotify | Fase 4 |
| 12 | Controladora física de DJ | Só mouse e teclado; aceitar controladoras MIDI | Só mouse e teclado primeiro | Fase 2 |
| 13 | Velocidade ao longo da mixagem | Uma velocidade por grupo de músicas; mudança gradual de BPM no projeto | Decidido em 23/12/2026: a primeira. De um grupo para outro, a Subida. Cada clipe guarda a sua velocidade, e o projeto terá marcas de andamento ([ADR 0009](adr/0009-transicao-entre-musicas.md)) | Fase 1 |
| 14 | Separação em stems e letras | Spleeter, Demucs; letra pronta (LRCLIB) ou transcrita (Whisper) | Decidido em 21/12/2026: Demucs, e sem Whisper, por errar em voz cantada e pesar demais. Letras: LRCLIB (sugestão) | Fase 3B |

### Base do app: C++ com JUCE ou Rust com fastframe

Decidido em 19/12/2026: a base fica em C++ com JUCE. Os dois rodam no Windows e no Linux, mas o fastframe cobre a casca do app e não o motor de um estúdio. O fastframe é a base do Spotifast e do ZapFast, do mesmo criador.

| Critério | C++ com JUCE | Rust com fastframe |
| --- | --- | --- |
| Windows (prioridade) | Suportado | Suportado, junto com Linux e macOS |
| Interface | Componentes JUCE ou React no WebView | egui desenhado na GPU, sem WebView; temas, painéis encaixáveis e ícones prontos |
| Motor de áudio | Grafo de áudio, mixagem e efeitos no próprio JUCE | fastframe-audio só toca e grava; mixer, efeitos e grafo feitos à mão |
| Plugins VST3 (RF-15) | Hospeda VST3 | rack 0.4.8: VST3 experimental no Linux, CLAP só planejado |
| Ajuste de tempo | Rubber Band ou Signalsmith direto em C++ | signalsmith-stretch 0.1.3, camada Rust ainda antes da 1.0 |
| Integração com o desktop | Feita à mão | Bandeja, notificações, teclas de mídia e atualização assinada prontas |
| Licença | Starter grátis até US$ 20 mil de receita, sem tela de abertura | MIT |

Rust com fastframe faz mais sentido se o estúdio ficar só com tocar, cortar e mixar faixas, sem plugins de terceiros.

Fontes: [fastframe](https://fastframe.dev), [Spotifast](https://raw.githubusercontent.com/crmne/spotifast/main/README.md), [licença do JUCE 8](https://forum.juce.com/t/amendments-to-the-juce-end-user-licence-agreement-for-juce-8/61265), [rack](https://docs.rs/crate/rack/latest), [signalsmith-stretch](https://docs.rs/crate/signalsmith-stretch/0.1.3).

## Guia para agentes de código

Este documento é a fonte da verdade do projeto: cada tarefa pedida a um agente cita os códigos RF e RNF que ela cobre. As regras de trabalho ficam em [AGENTS.md](../AGENTS.md), na raiz do repositório, e valem para todos os agentes.

Estrutura atual do repositório

```
core/          modelo, comandos, barramento, trabalhos longos e versão do app
contract/      esquema, validação e ponte entre JSON e o barramento
storage/       criação, abertura, salvamento e recuperação de projetos
audio/         integração com o Tracktion, por enquanto só a consulta de versão
app/           janela, WebView e ligação entre as partes (C++)
ui/            interface (React no WebView)
probes/        provas de áudio, carga, time-stretch e correções do Tracktion
third_party/   configuração do Tracktion e correções locais
tests/         testes que cruzam módulos
docs/          este documento e o registro de decisões
```

O contrato depende de `core`. O armazenamento usa `core` e `contract`. Só `audio` liga o Tracktion como dependência privada entre as bibliotecas do app. Os cabeçalhos públicos de `audio` não expõem tipos dele. As provas em `probes/` podem usá-lo diretamente ([ADR 0003](adr/0003-tracktion-engine.md)).

Pastas sugeridas para as próximas fases

```
media/         leitura de áudio e vídeo com FFmpeg, fase 1
analysis/      análise e preparo de velocidade, fase 1; stems, fase 3B
library/       músicas, fase 1; votos guardados, fase 2; Spotify e MusicBrainz, fase 4
mix/           ordem da fila e transições automáticas, fase 1
live/          decks ao vivo, fase 2
mcp/           servidor MCP local (C++), fase 1B
bridge/        ponte de agentes (TypeScript: Claude Code, Codex e OpenRouter), fase 1B
room/          sala com ouvintes, fases 1C e 4
```

Cada pasta nasce quando a fase dela começa.

**Fontes consultadas em 19/12/2026**

- [T3 Code, análise técnica de Flavio Copes](https://flaviocopes.com/t3-code)
- [Codex App Server, documentação](https://learn.chatgpt.com/docs/app-server)
- [Claude Code, termos e autenticação](https://code.claude.com/docs/en/legal-and-compliance)
- [Anthropic: uso do Agent SDK e do `claude -p` com a assinatura](https://support.claude.com/en/articles/15036540-use-the-claude-agent-sdk-with-your-claude-plan) (conferida em 24/12/2026)
- [Spotify: mudanças de novembro de 2024](https://developer.spotify.com/blog/2024-11-27-changes-to-the-web-api)
- [Spotify: changelog de fevereiro de 2026](https://developer.spotify.com/documentation/web-api/references/changes/february-2026)
- [Spotify: changelog de dezembro de 2026](https://developer.spotify.com/documentation/web-api/references/changes/december-2026)
- [Spotify: níveis de acesso](https://developer.spotify.com/personal/documentation/web-api/concepts/access-tiers)
- [Spotify: anúncio de 08/12/2026](https://developer.spotify.com/personal/blog/2026-12-08-updates-to-spotify-for-developers)
- [MusicBrainz: limite de pedidos](https://musicbrainz.org/doc/MusicBrainz_API/Rate_Limiting)
