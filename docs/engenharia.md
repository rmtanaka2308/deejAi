# Estúdio de música com IA: documento de engenharia

Dec 19, 2026 · @Ricardo Tanaka

## Visão geral

Um estúdio de música desktop, completo como o FL Studio, em que o iniciante edita à mão ou pede em texto e a IA faz a edição no mesmo projeto. É o “Cursor da música”: o projeto aberto é o código, e a IA é o par que mexe nele.

- **Tipo:** projeto pessoal, sem fins lucrativos, desenvolvido por vibe coding (agentes de IA escrevem o código).
- **Público:** iniciantes em produção e mixagem, que aprendem vendo a IA fazer e desfazendo à mão.
- **Diferencial:** emendar trechos de músicas diferentes com análise de batida e tom, e o modo sala, em que um grupo vota no tema e uma IA faz de DJ.

**Objetivos**

1. Estúdio multitrack com mixer, efeitos e automação, usável sem IA.
2. Toda ação do estúdio disponível como ferramenta para a IA, com desfazer igual ao da edição manual.
3. IA usando a assinatura que o usuário já tem (Claude Code ou Codex), sem chave de API.
4. Emendas entre músicas no tempo e no tom certos, por arrastar ou por texto.
5. Modo sala para festas e grupos de amigos.

**Fora de escopo**

- Tocar ou baixar áudio do Spotify. O Spotify serve só para ler gosto e importar playlists.
- Publicar, hospedar ou distribuir músicas de terceiros.
- Gerar música com modelos de IA (o app edita áudio que o usuário já tem).
- Versão web ou mobile nesta primeira fase.

## Decisões já tomadas

Este arquivo, no repositório, é a versão oficial do documento; toda mudança entra por pull request. Estas decisões foram fechadas por Ricardo em dezembro de 2026 e valem como requisito. O que vier marcado como **sugestão** no resto do documento ainda pode mudar.

| Área | Decisão |
| --- | --- |
| Plataforma | App desktop. Motor de áudio em C++ com JUCE 9. Windows primeiro; Linux e macOS depois. |
| Experiência | Simples, para iniciantes. Tema escuro com o clima do Steam (azul-marinho e cinza-azulado), com identidade própria. Controles avançados ficam escondidos até serem pedidos. |
| Repositório | Público, com licença AGPLv3. |
| Processo | Claude planeja, orquestra, revisa e integra com testes e revisão aprovados. Codex escreve o C++ central, Antigravity escreve React, TypeScript, CI e o C++ fora da thread de áudio, Codex 6.3 cuida do design. A carga é dividida entre Codex e Antigravity. Ricardo decide produto, visual, arquitetura, dependências e fim de fase. |
| Estúdio | Completo, tipo FL Studio: multitrack, mixer, efeitos, automação. Edição manual e pela IA no mesmo projeto. |
| Conta da IA | Sem chave de API. O app roda o Claude Code ou o Codex já instalados e logados na assinatura do usuário, como faz o T3 Code. |
| Como a IA edita | O estúdio expõe suas funções (cortar, mover, efeitos, volume e o resto) como ferramentas via MCP. |
| Emendar trechos | Detecta BPM, batidas, tom e blocos de 8, 16 ou 32 batidas. Ajusta o tempo sem mudar o tom e avisa se os tons combinam. Uso por arrastar ou por pedido em texto. |
| Entrada de arquivos | Qualquer áudio ou vídeo que o FFmpeg abra. |
| Spotify | Só para importar playlists e ler gosto. Nunca como fonte de áudio. |
| Modo sala: gosto | Cada pessoa conecta o Spotify e o app lê as músicas e artistas mais ouvidos. |
| Modo sala: gêneros | MusicBrainz como base. |
| Modo sala: votação | Mais votos vence. Empate segue a ordem de chegada (FIFO). |
| Modo sala: música | Do tema vencedor, que todos ou a maioria tenham em comum, tocada da biblioteca de arquivos de quem hospeda. |
| Modo sala: DJ | IA por padrão, escolhendo o ponto de troca. Qualquer pessoa da sala pode assumir como DJ. |

## Requisitos funcionais

Cada requisito tem um código (RF-xx) para que agentes de código e tarefas possam citá-lo. A fase indica quando ele entra (ver Fases e MVP).

| Código | Requisito | Fase |
| --- | --- | --- |
| RF-01 | Criar, abrir, salvar e salvar como um projeto (pasta com arquivo de projeto e mídias). | 1 |
| RF-02 | Importar qualquer áudio ou vídeo que o FFmpeg abra; do vídeo, extrair só o áudio. | 1 |
| RF-03 | Linha do tempo multitrack com clipes de áudio: mover, cortar, dividir, duplicar, apagar, aparar bordas, fade de entrada e saída. | 1 |
| RF-04 | Transporte: tocar, pausar, parar, loop de região, metrônomo, BPM e compasso do projeto, grade e snap por batida. | 1 |
| RF-05 | Mixer: volume, pan, mudo, solo por canal; barramentos (bus) e master; medidores de pico e RMS. | 1 |
| RF-06 | Efeitos por canal em cadeia: EQ, compressor, reverb, delay, filtro passa-alta e passa-baixa, limitador no master. | 1 |
| RF-07 | Desfazer e refazer ilimitados na sessão, iguais para ações manuais e da IA. | 1 |
| RF-08 | Exportar o projeto ou uma região para WAV, FLAC e MP3. | 1 |
| RF-09 | Painel de chat com a IA dentro do estúdio, mostrando o que ela vai fazer e o que fez. | 2 |
| RF-10 | Toda ação de RF-01 a RF-08 disponível como ferramenta MCP, com os mesmos parâmetros e validações. | 2 |
| RF-11 | Escolher o agente (Claude Code ou Codex), ver se está instalado e logado, e mostrar como logar quando não estiver. | 2 |
| RF-12 | Modo de aprovação: a IA propõe as mudanças, o usuário aceita ou rejeita; ou aplica direto. As mudanças da IA ficam agrupadas em um passo de desfazer por pedido. | 2 |
| RF-13 | Automação de parâmetros (volume, pan, qualquer parâmetro de efeito) com curvas editáveis na linha do tempo. | 3A |
| RF-14 | Piano roll e instrumentos MIDI simples (sampler e sintetizador básico). | 3C |
| RF-15 | Suporte a plugins VST3 (e AU no macOS) de terceiros. | 4 |
| RF-16 | Analisar cada faixa importada: BPM, grade de batidas, downbeats, tom, blocos de 8, 16 e 32 batidas, e seções (intro, verso, refrão). Guardar em cache. | 3A |
| RF-17 | Ajustar o tempo de um clipe ao BPM do projeto sem mudar o tom (time-stretch), e mudar o tom sem mudar o tempo (pitch-shift). | 3A |
| RF-18 | Indicar se dois trechos combinam em tom pela roda de Camelot e sugerir transposição. | 3A |
| RF-19 | Emendar trechos: arrastar um trecho até o outro e o app alinha batidas e blocos; ou pedir em texto (“emenda o refrão da A no verso da B”). | 3B |
| RF-20 | Tipos de transição: corte seco, crossfade, troca de graves (EQ), filtro, e troca por stems quando houver separação. | 3B |
| RF-21 | Separar uma faixa em stems (voz, bateria, baixo, outros). | 3B |
| RF-22 | Conectar o Spotify, importar playlists e casar cada faixa com arquivos da biblioteca local. | 4 |
| RF-23 | Biblioteca local: escanear pastas, ler tags, guardar análise, buscar por artista, título, gênero, BPM e tom. | 3B |
| RF-24 | Modo sala: criar sala, convidar pessoas, cada uma conecta o Spotify. | 5 |
| RF-25 | Modo sala: calcular o gosto em comum (artistas, gêneros) e sugerir temas. | 5 |
| RF-26 | Modo sala: votar em temas; mais votos vence; empate segue a ordem de chegada (FIFO). | 5 |
| RF-27 | Modo sala: escolher a próxima música do tema vencedor na biblioteca de quem hospeda e fazer a transição no ponto certo. | 5 |
| RF-28 | Modo sala: DJ de IA por padrão; qualquer pessoa pode assumir como DJ humano e devolver. | 5 |
| RF-29 | Referências no chat: a pessoa seleciona um ou mais trechos da música e eles aparecem no chat, onde podem ser ouvidos com um clique e citados no pedido. Com `@`, ela cita outros objetos do projeto (faixa, clipe, efeito, marcador, mídia). | 2 |

## Requisitos não funcionais

O áudio nunca pode falhar por causa da IA, da rede ou da interface: a thread de áudio é isolada e tem prioridade sobre tudo.

| Código | Requisito | Meta |
| --- | --- | --- |
| RNF-01 | Latência de saída com buffer de 256 amostras a 48 kHz | cerca de 5 ms, sem estalos em PC médio. No Windows, medir com WASAPI exclusivo ou ASIO; o modo compartilhado pode ficar acima da meta |
| RNF-02 | Thread de áudio sem alocação de memória, locks ou chamadas de sistema | regra obrigatória, verificada em revisão e, onde o compilador permitir, por RealtimeSanitizer na CI de Linux. As travas internas do Tracktion são a única exceção ([ADR 0003](adr/0003-tracktion-engine.md)) |
| RNF-03 | Projeto de 32 faixas com 4 efeitos cada tocando sem falhas | PC com 8 núcleos e 16 GB de RAM |
| RNF-04 | Sistemas operacionais | Windows primeiro (PC desktop do Ricardo); Linux e macOS depois |
| RNF-05 | Uma ação da IA via MCP é aplicada e confirmada | menos de 100 ms por ferramenta, sem contar o tempo do modelo. Em operações longas (importar, exportar, analisar, separar stems), o prazo vale para confirmar o início; progresso e conclusão são avisados depois ([ADR 0006](adr/0006-operacoes-longas-como-trabalhos.md)). Nas edições, vale a confirmação no rascunho do pedido ([ADR 0005](adr/0005-pedido-da-ia-em-rascunho.md)) |
| RNF-06 | A IA nunca edita o arquivo de projeto direto no disco | só pelas ferramentas MCP, que validam e passam pelo desfazer |
| RNF-07 | Salvamento seguro | escrita em arquivo temporário e troca atômica; autosave a cada 2 minutos |
| RNF-08 | Análise de faixas fora da thread de áudio, com cache | faixa de 4 min analisada em menos de 30 s (sem stems) |
| RNF-09 | Credenciais | o app não guarda login do Claude Code ou do Codex; tokens do Spotify no cofre do sistema (Secret Service no Linux, Windows Credential Manager, Keychain) |
| RNF-10 | Privacidade no modo sala | só gosto agregado sai do aparelho de cada convidado; nenhum áudio trafega pela rede além da saída de som de quem hospeda |
| RNF-11 | Código preparado para agentes | módulos pequenos, testes automáticos por módulo, CI rodando build e testes a cada commit |
| RNF-12 | Licenças | toda dependência com licença compatível com a AGPLv3 do projeto; registrar licença de cada uma num arquivo THIRD\_PARTY.md |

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
| Ponte de agentes | TypeScript (Node) | Inicia e conversa com Claude Code ou Codex, repassa eventos ao chat | Binário oficial `claude` em stream-json para o Claude Code (sugestão; ver decisão 6); codex app-server (JSON-RPC por stdio) para o Codex. Mesmo modelo do T3 Code |
| Importador de mídia | C++ | Abre qualquer áudio ou vídeo e converte para PCM interno | FFmpeg (libavformat, libavcodec, libswresample) |
| Analisador | C++ | BPM, batidas, downbeats, tom, blocos, seções | Essentia (sugestão; licença AGPL, ok para uso pessoal) |
| Separador de stems | Python ou ONNX | Voz, bateria, baixo, outros | Demucs (sugestão), rodando como processo separado |
| Time-stretch e pitch | C++ | Mudar tempo sem mudar tom e vice-versa | Signalsmith Stretch, preparado por nós em segundo plano antes de tocar ([ADR 0004](adr/0004-time-stretch-pre-renderizado.md)) |
| Biblioteca local | C++ | Escaneia pastas, lê tags, guarda análise e gêneros | SQLite; TagLib para tags (sugestão) |
| Integração Spotify | C++ ou TypeScript | Login OAuth com PKCE, top artistas e músicas, playlists | Spotify Web API |
| Integração MusicBrainz | C++ ou TypeScript | Gêneros e tags por artista e gravação, casamento por ISRC | MusicBrainz Web Service v2 |
| Servidor da sala | C++ ou TypeScript | Sessão, convidados, votos, fila de temas, escolha da próxima faixa | WebSocket (arquitetura de rede em aberto) |
| DJ automático | C++ | Escolhe ponto de troca e tipo de transição, agenda no motor | Usa Analisador e Time-stretch |

## Formato de dados do projeto

Sugestão: um projeto é uma pasta com um arquivo `projeto.json` legível, as mídias copiadas ou referenciadas e um cache de análise. JSON legível ajuda a depurar e deixa a IA ler o estado, mas ela só escreve pelas ferramentas MCP (RNF-06).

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
- Um clipe sem time-stretch guarda a duração em amostras (`lengthSamples`). Ao mudar o BPM, o início acompanha a batida e o áudio mantém velocidade e duração; podem surgir espaços ou sobreposições. `lengthBeats` só vale para clipes com `stretch` ligado (fase 3A).
- Campo `formatVersion` com migração automática entre versões.
- A análise automática (BPM, batidas, tom) fica no cache, não no projeto, e é refeita se o arquivo mudar. As correções feitas à mão ficam no projeto, junto da mídia, passam pelo desfazer e têm prioridade sobre o cache.

O exemplo abaixo mostra um projeto da fase 3A em diante e usa ids curtos só para facilitar a leitura; no arquivo real, todo id é um UUID.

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
          "startBeat": 0.0, "lengthBeats": 64.0, "sourceOffsetSamples": 960000,
          "stretch": { "mode": "syncToProject", "originalBpm": 120.0 },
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

## Integração com a IA: Claude Code e Codex via MCP

O app não fala com nenhuma API de modelo. Ele inicia o Claude Code ou o Codex já instalados no PC, logados pelo próprio usuário, e entrega a eles as ferramentas do estúdio por MCP. É o mesmo modelo do [T3 Code](https://flaviocopes.com/t3-code): um servidor local inicia a ferramenta de cada fornecedor e traduz o protocolo dela para uma interface única.

**Como cada agente é iniciado**

| Agente | Como a ponte conversa | Login | Como recebe as ferramentas |
| --- | --- | --- | --- |
| Claude Code | Binário `claude` oficial, sem modificação, em modo stream-json; ou Claude Agent SDK em TypeScript, que é o que o T3 Code usa | `claude auth login`, feito pelo usuário no fluxo da Anthropic | Arquivo de configuração MCP passado na inicialização, apontando para o servidor local do estúdio |
| Codex | `codex app-server`: JSON-RPC 2.0 por stdio, uma mensagem JSON por linha ([documentação](https://learn.chatgpt.com/docs/app-server)) | `codex login` ou “Sign in with ChatGPT” | Configuração de servidores MCP do Codex (métodos `config/*` do app-server) |

No Codex, a ponte usa `initialize`, `thread/start` e `turn/start` para mandar o pedido, `turn/interrupt` para parar, e recebe `item/agentMessage/delta`, `item/started`, `item/completed` e `turn/completed` para mostrar o progresso no chat.

**Regras de uso das assinaturas (verificado em 19/12/2026)**

- A Anthropic permite que o usuário entre com a própria assinatura no binário oficial do Claude Code, sem modificação. O app não pode coletar, guardar ou repassar tokens de login do Claude ([termos do Claude Code](https://code.claude.com/docs/en/legal-and-compliance)).
- Os termos também dizem que quem constrói produtos com o Agent SDK deve usar chave de API. Como o projeto é pessoal e roda a conta do próprio Ricardo, a opção mais segura é chamar o binário `claude` direto (sugestão; ver Decisões em aberto).
- Segundo a [VentureBeat](https://venturebeat.com/technology/anthropic-reinstates-openclaw-and-third-party-agent-usage-on-claude-subscriptions-with-a-catch), desde junho de 2026 o uso programático (`claude -p`, SDK, ferramentas de terceiros) consome um crédito mensal separado do plano (US$ 20 no Pro, US$ 100 no Max 5x). Vale conferir esse saldo na conta antes de usar muito.

**Ferramentas MCP do estúdio (primeira lista, sugestão)**

As ferramentas se dividem em três tipos. As de **edição** são comandos do barramento: validam os parâmetros, aplicam no modelo e entram no desfazer. As de **leitura** e de **sessão** (tocar, salvar, exportar) também validam os parâmetros, mas não entram no desfazer. Toda ferramenta que muda algo devolve o novo estado resumido do objeto.

| Grupo | Ferramentas |
| --- | --- |
| Leitura | `get_project`, `list_tracks`, `get_track`, `get_clip`, `list_media`, `get_analysis`, `get_mix_report` |
| Arranjo | `import_media`, `add_track`, `remove_track`, `create_clip`, `move_clip`, `split_clip`, `trim_clip`, `duplicate_clip`, `delete_clip`, `set_clip_fades` |
| Mixer | `set_volume`, `set_pan`, `set_mute`, `set_solo`, `route_track`, `add_bus` |
| Efeitos | `add_effect`, `remove_effect`, `set_effect_params`, `list_effect_types` |
| Automação | `add_automation_points`, `clear_automation` |
| Tempo e tom | `set_project_tempo`, `set_time_signature`, `sync_clip_to_tempo`, `set_clip_pitch`, `check_key_compatibility` |
| Emendas | `find_sections`, `splice`, `create_transition`, `separate_stems` |
| Sessão | `create_project`, `open_project`, `save_project`, `save_project_as`, `play`, `play_region`, `pause`, `stop`, `set_loop`, `set_metronome`, `set_snap`, `export`, `undo`, `redo` |

A IA não ouve o áudio. Para ela mixar, `get_mix_report` devolve números: loudness (LUFS) por faixa e no master, picos, energia por banda de frequência e conflitos de grave entre faixas (sugestão).

**Referências no chat (RF-29)**

- Um **trecho** é um intervalo em batidas em uma ou mais faixas. Com o chat aberto, selecionar na linha do tempo já cria a referência; com ele recolhido, um botão cita a seleção. Um pedido pode ter várias.
- Cada referência mostra nome, faixa e compassos, e pode ser removida. Clicar em um trecho toca só aquele intervalo, com as faixas selecionadas, sem mudar mudo, solo ou qualquer coisa do projeto.
- `@` abre uma lista com busca dos objetos do projeto: faixas, clipes, efeitos, marcadores e mídias.
- O agente recebe o tipo, o `id` e, nos trechos, o início e o fim em batidas. Nunca recebe só o nome, que pode se repetir.
- A referência aponta para o projeto, não guarda uma cópia do áudio. Se o objeto mudar, ela acompanha; se for apagado, aparece como indisponível, e o app avisa antes de enviar o pedido.
- As referências limitam o pedido: se a IA precisar mexer fora delas, isso aparece destacado na proposta (sugestão).

**Segurança do agente**

- O agente roda com as ferramentas nativas de arquivo e terminal desligadas, só com as do estúdio (sugestão).
- O servidor MCP escuta só em 127.0.0.1, com um token gerado a cada sessão.
- Cada pedido no chat trabalha em um rascunho do projeto e entra no fim como um grupo no desfazer, com o nome do pedido, para desfazer tudo de uma vez ([ADR 0005](adr/0005-pedido-da-ia-em-rascunho.md)).

## Emendar trechos: análise e transições

Uma emenda boa precisa de três coisas: mesmo tempo, troca no começo de um bloco e tons que combinem. O app calcula as três na importação e as usa tanto no arrastar quanto no pedido em texto. Referências de comportamento: djay, DJ.Studio, Rekordbox e Serato.

**Análise de cada faixa (RF-16)**

1. Decodificar com FFmpeg para mono 44,1 kHz só para análise.
2. Detectar BPM e a grade de batidas, aceitando pequenas variações de tempo.
3. Detectar downbeats (o primeiro tempo de cada compasso).
4. Agrupar compassos em blocos de 8, 16 e 32 batidas a partir do primeiro downbeat forte.
5. Detectar o tom (ex.: Lá menor) e converter para a notação Camelot (ex.: 8A).
6. Segmentar em seções (intro, verso, refrão, ponte, fim) por mudança de energia e repetição.
7. Guardar tudo no cache com a confiança de cada valor; o usuário pode corrigir BPM, primeiro tempo e tom à mão, e a correção fica no projeto.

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
| Troca de graves | Corta os graves de B, sobe B, e na troca tira os graves de A e devolve os de B | 16 a 32 batidas |
| Filtro | Passa-alta em A subindo até sumir enquanto B entra | 8 a 16 batidas |
| Troca por stems | Entra a bateria de B, depois baixo, depois voz, enquanto A sai na ordem inversa | 16 a 32 batidas |

**Bibliotecas sugeridas (não decididas)**

- **Essentia:** BPM, batidas, tom e descritores de energia. Licença AGPL, sem problema para uso pessoal.
- **madmom ou Beat This:** alternativa em Python para batidas e downbeats, mais precisa em música eletrônica, rodando como processo separado.
- **Signalsmith Stretch:** time-stretch e pitch-shift (MIT). Alternativa a reavaliar na fase 3A: Rubber Band Library (GPL).
- **Demucs:** separação em 4 stems. Lento em CPU; vale rodar em segundo plano e guardar o resultado na pasta `stems/`.

## Modo sala

Um grupo entra numa sala, cada pessoa conecta o Spotify, o app acha o gosto em comum e toca da biblioteca de quem hospeda, mudando o tema conforme os votos. A maior limitação hoje vem do Spotify: um app pessoal aceita o dono mais 5 pessoas (ver Integrações externas).

**Papéis**

- **Anfitrião:** roda o estúdio no PC, tem a biblioteca de arquivos, a saída de som e o app registrado no Spotify.
- **Convidado:** entra pelo celular ou PC, conecta o Spotify, sugere e vota em temas.
- **DJ:** a IA por padrão. Qualquer pessoa pode assumir; só um DJ humano por vez, e ele pode devolver para a IA.

**Gosto em comum (RF-25)**

1. Para cada pessoa, ler top artistas e top músicas (períodos curto e médio) pela Spotify Web API.
2. Para cada artista, buscar gêneros e tags no MusicBrainz; para cada música, casar pelo ISRC quando houver.
3. Montar o perfil da pessoa: peso por artista e por gênero.
4. Para cada faixa da biblioteca do anfitrião, calcular a nota: fração de pessoas que têm o artista, mais um peso menor para quem tem o gênero.
5. Sugerir como temas os gêneros com mais pessoas em comum e faixas disponíveis na biblioteca.

O perfil de cada convidado fica só na memória da sala e some quando ela fecha (RNF-10).

**Fila de temas e votação (RF-26)**

Regra decidida: mais votos vence; empate segue a ordem de chegada (FIFO). Exemplo do Ricardo: X pede eletrônica e, como ninguém pediu mais nada, a vibe muda para eletrônica. Depois Y pede um tema e Z pede um terceiro. Se ninguém mais votar, Y vem antes de Z; se o tema de Z ganhar votos, ele passa na frente.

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

No modo sala, o loopback não serve para o celular do convidado: fora dele o Spotify [exige HTTPS no endereço de retorno](https://developer.spotify.com/documentation/web-api/concepts/redirect_uri). A página servida pela rede local vai precisar de uma solução com HTTPS, a decidir antes da fase 5 (decisão 3).

**MusicBrainz**

- Web Service v2 em JSON: busca de artista por nome, gravação por ISRC, com `inc=genres+tags`.
- Limite de 1 pedido por segundo por IP, em média; acima disso o servidor responde 503 ([regras de limite](https://musicbrainz.org/doc/MusicBrainz_API/Rate_Limiting)).
- Todo pedido precisa de um User-Agent com nome do app e um contato (URL ou e-mail).
- Guardar respostas em cache local (SQLite) por artista e por ISRC; a fila de pedidos respeita o limite.
- Antes de a sala abrir, pré-carregar os gêneros dos artistas da biblioteca do anfitrião (sugestão).

## Fases e MVP

O MVP são as fases 0 a 2: um estúdio de áudio simples que funciona sozinho e que a IA já consegue editar. Cada fase só começa quando o critério de saída da anterior passa. A ordem é sugestão.

1. **Fase 0, fundação:** projeto compilando, CI e dois testes de risco. Saída: build e testes passando no Windows e no Linux; uma linha do tempo de 32 faixas fluida no WebView; um WAV tocando com a latência medida. Se a linha do tempo não ficar fluida, a decisão 5 volta para Ricardo.
2. **Fase 1, estúdio base:** RF-01 a RF-08. Saída: importar 3 arquivos (MP3, FLAC e um vídeo MP4), arranjar, mixar com EQ e compressor, desfazer tudo, salvar, reabrir e exportar um WAV igual ao que tocou.
3. **Fase 2, IA editando:** RF-09 a RF-12 e RF-29. Saída: selecionar dois trechos, ouvi-los pelo chat, citar uma faixa com `@` e pedir uma mudança que só afete o que foi citado; e pedir em texto “abaixa a faixa 2 em 3 dB, corta os 8 primeiros compassos e põe um reverb leve na voz” no Claude Code e no Codex, ver as mudanças no projeto e desfazer tudo com um passo.
4. **Fase 3A, análise e tempo:** RF-13, RF-16 a RF-18. Saída: duas músicas com BPMs diferentes tocando no mesmo tempo, sem mudar o tom, com aviso de compatibilidade.
5. **Fase 3B, emendas, stems e biblioteca:** RF-19 a RF-21, RF-23. Saída: emendar o refrão de uma música no verso de outra com BPMs diferentes, no bloco certo, sem mudar o tom, por arrastar e por texto.
6. **Fase 3C, MIDI:** RF-14. Saída: escrever uma melodia no piano roll, tocá-la com o sampler e com o sintetizador, e exportar.
7. **Fase 4, Spotify e plugins:** RF-15 e RF-22. Saída: importar uma playlist do Spotify e ver quais faixas existem na biblioteca local.
8. **Fase 5, modo sala:** RF-24 a RF-28. Saída: 3 pessoas numa sala, votos mudando o tema, o DJ de IA trocando de faixa no fim de um bloco, e alguém assumindo como DJ e devolvendo.

Dentro de cada fase, a sugestão é pedir aos agentes uma tarefa por requisito, com teste automático, e só juntar ao código principal com o build e os testes passando.

## Decisões em aberto

Três decisões vieram da conversa (1 a 3); as outras surgiram ao escrever este documento. Nenhuma das que seguem abertas trava a fase 1.

| # | Decisão | Opções | Sugestão | Trava |
| --- | --- | --- | --- | --- |
| 1 | Download de músicas | Fora do app, ou dentro | Fora do app: o estúdio só abre arquivos que o usuário já tem. Sugerido na conversa e ainda não confirmado | Fase 3B |
| 2 | Transição padrão | Corte seco ou suave | Suave (troca de graves) quando BPM e tom combinam; corte seco no início de bloco quando não combinam | Fase 3B |
| 3 | Rede do modo sala | Rede local com página web e QR code; servidor na nuvem; ponto a ponto | Rede local: o PC do anfitrião serve a página da sala, convidados entram pelo celular lendo um QR code. O login do Spotify pelo celular exige HTTPS, ainda sem solução definida | Fase 5 |
| 4 | Limite de 6 contas Spotify | Aceitar; permitir convidado sem Spotify escolhendo artistas à mão; somar Last.fm | Aceitar o limite e deixar convidado sem Spotify escolher 5 artistas à mão | Fase 5 |
| 5 | Tecnologia da interface | JUCE nativo; React dentro do WebView do JUCE 8 | Decidido em 19/12/2026: React no WebView, porque agentes de código escrevem React melhor que UI em JUCE, e o motor continua em C++ | Fase 1 |
| 6 | Como iniciar o Claude Code | Binário `claude` em stream-json; Claude Agent SDK | Binário direto, por ficar mais claro dentro dos termos da Anthropic para uso com assinatura. Com o repositório público isso pesa mais, porque outras pessoas usariam as próprias contas e o SDK pede chave de API | Fase 2 |
| 7 | Duração de um tema | 1 faixa; N faixas; até alguém votar | Continua até haver tema na fila; troca no próximo ponto de troca | Fase 5 |
| 8 | Outros sistemas | Só Windows; Windows e Linux; os três | Decidido: Windows primeiro, porque o desenvolvimento acontece no PC desktop do Ricardo (substitui a decisão anterior, de Linux primeiro) | Fase 4 |
| 9 | Bibliotecas de análise e stretch | Essentia ou madmom/Beat This; Rubber Band ou Signalsmith Stretch | Análise: testar as duas com 10 faixas e ficar com a mais precisa. Stretch decidido em 19/12/2026: Signalsmith, preparado antes de tocar ([ADR 0004](adr/0004-time-stretch-pre-renderizado.md)) | Fase 3A |
| 10 | Motor de áudio | Próprio sobre o JUCE; Tracktion Engine | Decidido em 19/12/2026: Tracktion com correções nossas ([ADR 0003](adr/0003-tracktion-engine.md)), travado na versão atual ([ADR 0007](adr/0007-tracktion-travado.md)) | Fase 1 |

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
mcp/           servidor MCP local (C++), fase 2
bridge/        ponte de agentes (TypeScript: Claude Code e Codex), fase 2
analysis/      análise, stretch, stems, fase 3
library/       biblioteca local, Spotify, MusicBrainz, fases 3 e 4
room/          modo sala, fase 5
```

Cada pasta nasce quando a fase dela começa.

**Fontes consultadas em 19/12/2026**

- [T3 Code, análise técnica de Flavio Copes](https://flaviocopes.com/t3-code)
- [Codex App Server, documentação](https://learn.chatgpt.com/docs/app-server)
- [Claude Code, termos e autenticação](https://code.claude.com/docs/en/legal-and-compliance)
- [VentureBeat sobre o crédito de uso programático](https://venturebeat.com/technology/anthropic-reinstates-openclaw-and-third-party-agent-usage-on-claude-subscriptions-with-a-catch)
- [Spotify: mudanças de novembro de 2024](https://developer.spotify.com/blog/2024-11-27-changes-to-the-web-api)
- [Spotify: changelog de fevereiro de 2026](https://developer.spotify.com/documentation/web-api/references/changes/february-2026)
- [Spotify: changelog de dezembro de 2026](https://developer.spotify.com/documentation/web-api/references/changes/december-2026)
- [Spotify: níveis de acesso](https://developer.spotify.com/personal/documentation/web-api/concepts/access-tiers)
- [Spotify: anúncio de 08/12/2026](https://developer.spotify.com/personal/blog/2026-12-08-updates-to-spotify-for-developers)
- [MusicBrainz: limite de pedidos](https://musicbrainz.org/doc/MusicBrainz_API/Rate_Limiting)
