# Tela principal · proposta C

Referência para RF-01 a RF-08 (fase 1) e RF-09 a RF-12 e RF-29 (fase 2). Abra [o protótipo](tela-principal.html) localmente. O seletor de cenários pertence à demonstração. Trocar de cenário reinicia os exemplos. As ondas são desenhos. Arquivos, áudio, edição por arraste, medição e conversa real ficam para a implementação.

## Espaço para a música

- Projeto vazio abre em **Importar** com “Comece com um arquivo” e “Importar arquivo…”. Aceitar também arquivos soltos sobre a área central. Ao concluir, selecionar o primeiro clipe e ir para Arranjar. No exemplo, o botão carrega quatro faixas.
- De 1280 × 720 em diante, reservar no mínimo **300 px** para régua e faixas. Cabeçalhos de 300 px fazem parte da linha do tempo. Nenhum painel lateral. A largura restante pertence à música. Janelas maiores ampliam as ondas. Até 800 px de altura, reduzir primeiro os espaços das barras e a altura mínima de faixa de 84 para 78 px.
- Com 32 faixas, usar 52 px por linha. Retirar primeiro o volume do cabeçalho, disponível no mixer. Manter nome, Mudo, Solo e onda. Rolar as linhas na vertical com roda ou foco, com régua parada. Na implementação, deslocar régua e clipes juntos na horizontal, mantendo cabeçalhos visíveis. O mixer rola na horizontal independentemente. A página permanece parada.
- Sem faixas, ocultar o rodapé. Na fase 1, com faixas, mostrar apenas Mixer e Efeitos na barra de 44 px. Remover a IA também da ordem de foco. Na fase 2, acrescentar Assistente IA. Um único painel ocupa de 136 a 196 px adicionais (18% da altura, dentro desses limites). Trocar de painel preserva ajustes, rascunho e proposta. Repetir a escolha, usar “Recolher” ou Esc devolve a altura e o foco ao botão. Conteúdo longo rola dentro do painel.
- Usar [tokens.css](tokens.css). Segoe UI ou fonte do sistema em 14 px, apoio em 13, títulos em 18 e destaque em 24. Peso 600 para ações. Números da régua e relógio em Consolas ou monoespaçada. Espaços de 4, 8, 12, 16 e 24 px. Raios de 5 px nos controles e 9 nos painéis. Transição de borda em 140 ms, instantânea com redução de movimento. O que gira dá uma volta em 1,4 s e fica parado com redução de movimento.

## Contrato dos componentes

Tab e Shift+Tab percorrem controles na ordem visual. Nos botões, **ativar** significa clicar ou usar Enter ou Espaço. Foco visível, nome acessível e estado anunciado em toda entrada. Na versão em canvas, oferecer os mesmos alvos de teclado e nomes dos clipes. Edições passam pelo barramento de comandos e podem ser desfeitas.

| Componente | Função e estados | Mouse, teclado e texto |
| --- | --- | --- |
| Barra do projeto | Identifica “Projeto novo”, salvo, alterado ou com falha. Histórico disponível ou vazio. | Ativar “Projeto” para criar, abrir, salvar ou salvar como. Ativar “Desfazer” ou “Refazer”, também Ctrl+Z e Ctrl+Y. Sinalizar “Alterações sem salvar”. |
| Etapas | Atual sublinhada e anunciada como passo atual. Todas disponíveis em qualquer ordem. | Ativar “Importar” oferece arquivos. “Arranjar” recolhe o painel e oferece “Ver clipe”. “Mixar” abre o mixer. “Exportar” mostra a saída geral e oferece projeto ou trecho em WAV, FLAC ou MP3. Nunca iniciar exportação ao navegar. |
| Transporte | Parado, tocando, pausado. Repetição e metrônomo independentes com marca de seleção. | Ativar “Tocar”, “Pausar”, “Parar”, “Repetir trecho” ou “Metrônomo”. Espaço fora dos controles alterna reprodução. “Mais controles…” explica e reúne batidas por minuto (BPM), compasso e encaixe na grade. |
| Régua | Mostra compassos e região selecionada. | Clicar ou ativar “Ir ao compasso 7”. Arrastar para definir trecho ou usar Shift+setas na régua. |
| Cabeçalho de faixa | Nome selecionado sublinhado. Alto-falante riscado e “Mudo” silenciam a faixa. Fones e “Solo” deixam tocar só as marcadas. Mudo prevalece. | Ativar nome para direcionar efeitos. Ativar cada botão alterna ✓ e estado pressionado. Manter a explicação na barra inferior. Volume segue a regra do controle deslizante. |
| Clipe | Normal com onda e borda simples. Selecionado com borda dupla e ✓. Mudo com tracejado e “Sem som”. Arrastando mostra contorno de destino e compasso. Processando mostra “Preparando áudio…” e bloqueia edição até terminar. | Clicar ou ativar para selecionar. Arrastar corpo ou usar setas para mover. Arrastar borda para aparar. Menu de contexto ou Shift+F10 oferece “Aparar”, “Cortar”, “Dividir”, “Duplicar”, “Apagar” e “Entrada e saída suaves”. Esc cancela o arraste. |
| Cursor | Linha e triângulo indicam posição parada ou em reprodução. Relógio mostra tempo e compasso. | Clicar na régua ou ativar um compasso reposiciona. “Parar” retorna ao início. Cursor decorativo fora da ordem de foco. |
| Mixer | Recolhido ou aberto. Canais por faixa, grupos de canais e “Saída geral”. | Ativar “Mixer”. Roda com Shift ou setas no painel para rolar. Tab alcança cada volume e posição entre esquerda e direita (−1 a 1). Mudo e Solo usam as mesmas ações do cabeçalho. “Mais controles…” no canal revela grupos e destino do som. |
| Medidor | Pico, média de energia (RMS), silêncio e excesso. Manter valores em decibéis (dB) e “Som alto demais” junto ao alerta. | Leitura sem ação nem parada de Tab. Passar o mouse ou focar o volume associado explica “Pico é o nível mais alto”. Exemplo estático identificado. |
| Efeitos | Recolhidos ou abertos para a faixa escolhida. Cada efeito ligado ou desligado. | Ativar “Efeitos”. “Equalizador (EQ)” ajusta o brilho em “Agudos”. “Reverb” simula espaço em “Ambiente”. Arrastar ou usar setas. “Mais controles…” no painel revela ordem e demais efeitos de RF-06. |
| Assistente IA | Fase 2. Recolhido, conversa aberta, aguardando resposta, proposta ou resultado. “1 proposta” persiste na barra. | Ativar “Assistente IA”. Digitar e pressionar Enter ou clicar em “Enviar”. Apresentar faixa, antes e depois. Ativar “Aceitar” ou “Rejeitar”. Relatar o resultado e agrupar a edição em um desfazer. Em “Mais controles…”, escolher Claude Code ou Codex, orientar instalação e acesso, escolher aprovação ou aplicação direta. O exemplo aceita texto livre e sempre mostra a mesma proposta ilustrativa. |
| Botão | Repouso, ponteiro, foco, pressionado, indisponível. Alternância com ✓ e estado acessível. | Ativar “Aceitar”. Explicar indisponibilidade ao lado. Ícones acompanham rótulos. |
| Controle deslizante | Valor atual, foco, ajuste e limites. Exibir unidade e faixa associada. | Clicar no trilho, arrastar ou usar setas. Home e End vão aos extremos. Anunciar “Volume da voz, menos seis decibéis”. Agrupar o arraste em uma edição. |
| Aviso | Informação, sucesso, atenção ou erro com texto e símbolo. Anunciar sem roubar foco. | “Não foi possível abrir o arquivo.” Ativar “Tentar de novo” ou “Dispensar”. Manter erros até a pessoa agir. |
| Diálogo | Fechado ou modal, com título e foco interno. | Ativar “Mais controles…”. Tab circula dentro dele. “Fechar” ou Esc retorna ao acionador. |
| Dica | Oculta ou visível. Complementa o nome sem esconder instruções essenciais. | Mostrar ao apontar ou focar, por exemplo “Silenciar esta faixa”. Remover ao sair ou com Esc. Não recebe foco. |

## Referências na conversa · RF-29

Com o chat aberto, selecionar já cita: a pessoa está montando um pedido. Com ele recolhido, selecionar serve só para editar, e **Citar trecho…** anexa a seleção, para que ninguém envie música à IA por engano. Decisão do dono do projeto em 19/12/2026. Na fase 1, não exibir essa ação, marcas, contagem, campo nem busca.

| Componente | Estados e vínculo | Mouse, teclado e texto |
| --- | --- | --- |
| Seleção de trecho | Sem seleção, intervalo em edição, intervalo citado. O início e o fim incluem os compassos indicados. Um quadro tracejado com o mesmo número do pedido cobre as faixas escolhidas. | Ativar um clipe ou clicar no primeiro compasso e usar Shift+clique no último. Pelo teclado, ativar o primeiro e estender com Shift+← ou →. Com o chat aberto, a nova seleção substitui a última citada automaticamente, mantendo o número. Ctrl+clique ou Ctrl+Enter em um clipe mantém a anterior e cita mais um. Repetir um trecho já citado não o duplica. Em “Citar trecho…”, conferir ou escolher compassos e faixas de início e fim com os seletores. Ativar “Adicionar ao pedido”. Esc cancela. |
| Referência de trecho | “Trecho #1 · Voz até Bateria · compassos 3–6”. Em foco, contorno e marca correspondente à frente das outras. “Tocando” com ✓ e quadro contínuo. “Trecho apagado” indisponível com remoção ativa. | Apontar ou focar traz a marca à frente. Ativar para ouvir só esse intervalo e essas faixas. Ativar de novo para parar. Uma prévia por vez. O protótipo alterna apenas a indicação visual. O X na ponta da própria referência (dica “Remover do pedido”, nome acessível “Remover trecho 1”, área de 32 × 34 px) tira a referência do pedido e preserva a música. Se a origem foi apagada, explicar e pedir a remoção antes do envio. |
| Citação no texto | Texto livre, consulta após @, citação inserida. Exemplo “Ajuste @[Faixa · Voz]”. Na implementação, vincular ao identificador do objeto mesmo se o nome mudar. | Digitar @ no ponto de inserção e parte do nome. Clicar em um resultado ou confirmar com Enter. O foco permanece no texto. Selecionar e apagar a citação como texto. |
| Lista de citações | Vazia sem objetos (“Nenhum objeto para citar”), resultados por tipo e nome, busca sem resultado (“Nenhum resultado. Tente outro nome.”). Ocupa temporariamente o lugar dos anexos. | Incluir faixa, clipe, efeito, marcador e mídia. ↑ e ↓ percorrem resultados. Enter insere o escolhido. Esc fecha apenas a lista. Tab sai do campo. Sem lista, Enter envia e Shift+Enter quebra linha. |

- **Barra recolhida.** Anexar mantém o painel atual e atualiza a contagem junto a “Assistente IA”. Reabrir recupera texto e trechos. Na conversa, a lista tem rolagem própria e o campo continua visível. Tab chega a cada prévia e remoção. Números não mudam ao remover um item.
- **Envio.** Preservar a lista numerada e as citações no texto de “Seu pedido”. A proposta enumera em “Trechos usados” os números correspondentes. Enquanto aguarda decisão, manter as marcas e congelar os anexos enviados. Aceitar ou rejeitar libera o próximo pedido. No exemplo, todos os anexos são listados. No produto, mostrar somente os efetivamente usados pela IA.
- **Demonstração.** Escolher “Fase 2 · Trecho apagado” para conferir a indisponibilidade. O seletor não apaga arquivos.

## Contraste WCAG AA

Razões para 1, calculadas por script a partir dos valores hexadecimais dos tokens. Para cada canal sRGB dividido por 255, usar `c / 12,92` até 0,04045 e `((c + 0,055) / 1,055) ^ 2,4` acima. Luminância = 0,2126 R + 0,7152 G + 0,0722 B. Dividir a luminância maior acrescida de 0,05 pela menor acrescida de 0,05. Comparar antes de arredondar.

Exigir **4,5** para texto nas três superfícies e em ação, **3** para borda funcional, foco e gráficos. O número escuro sobre a marca amarela usa o par inverso de foco e base (13,98). A coluna divisória verifica apenas elementos gráficos que cruzam a grade. Linhas decorativas não delimitam controles. Traço indica combinação sem uso. O foco de 2 px fica separado de fundos claros por uma faixa escura. A alça do deslizante e o cursor também têm contorno escuro para atravessar trilho e ondas.

| Frente / fundo | surface-base | surface-panel | surface-raised | border-divider | action |
| --- | ---: | ---: | ---: | ---: | ---: |
| `--text-primary` | 14,90 | 12,10 | 8,91 | 6,72 | — |
| `--text-secondary` | 10,18 | 8,27 | 6,09 | 4,59 | — |
| `--border-control` | 7,18 | 5,83 | 4,30 | 3,24 | — |
| `--action` | 10,56 | 8,58 | 6,32 | 4,76 | — |
| `--text-on-action` | — | — | — | — | 10,09 |
| `--danger` | 8,76 | 7,12 | 5,24 | 3,95 | — |
| `--warning` | 11,77 | 9,56 | 7,04 | 5,31 | — |
| `--success` | 10,75 | 8,73 | 6,43 | 4,85 | — |
| `--focus` | 13,98 | 11,36 | 8,36 | 6,31 | — |
| `--track-sky` | 10,01 | 8,13 | 5,99 | 4,52 | — |
| `--track-mint` | 10,31 | 8,38 | 6,17 | 4,65 | — |
| `--track-lilac` | 8,85 | 7,19 | 5,29 | 3,99 | — |
| `--track-peach` | 10,03 | 8,15 | 6,00 | 4,52 | — |

## Sala simples com chat · fase 1

Abra [Sala](sala.html) com [tokens.css](tokens.css) na mesma pasta. O seletor mostra 20 cenas independentes. Só ele navega entre cenas. A onda é ilustrativa e os botões representam as ações descritas abaixo. O painel de reprodução mudou depois desse desenho: vale o que está na tabela a seguir. Sem arquivos, áudio, conta ou agente real.

O cabeçalho e os botões da fila também mudaram depois desse desenho e agora são ícones, como está na tabela a seguir. Em seguida vêm reprodução, fila em largura total e Assistente IA recolhível no rodapé. Na implementação, a lista rola entre reprodução e chat. Em janela estreita, quebrar os controles em linhas sem cortar os nomes. Na 1A, retirar o rodapé e seus controles da ordem de foco. Aplicam-se os contratos gerais de teclado, foco, aviso e diálogo da proposta C.

### Reprodução e fila · RF-30 a RF-32

| Componente | Comportamento na implementação |
| --- | --- |
| Botão com ícone | Só o desenho, da biblioteca Lucide, em uma área de 34 × 34 px. O nome aparece embaixo depois de 250 ms com o mouse parado, ou na hora ao chegar com o teclado, um de cada vez e sempre inteiro na janela. Some ao sair, ao clicar e com Esc. Bloqueado, fica apagado, continua na ordem do Tab e mostra o motivo no lugar do nome. O leitor de tela ouve o nome e o motivo. Vale igual no cabeçalho, na reprodução e na fila, e a barra da música mostra do mesmo jeito por que está parada. Erros, avisos, a pergunta antes de fechar e o convite da tela vazia continuam com botões escritos. |
| Cabeçalho | Projeto (menu com Novo projeto e Salvar como…), Abrir projeto, Salvar, o nome da mixagem, Desfazer e Refazer. Com algo sem salvar, Salvar ganha um ponto e se chama “Salvar · Alterações sem salvar”. “Salvando…” aparece escrito ao lado do nome da mixagem. Em janela estreita, o nome da mixagem desce para uma linha só dele. |
| Entrada | Soltar arquivos ou pasta, ou ativar Adicionar músicas ou Adicionar pasta, que são ícones na fila e botões escritos na tela vazia. Mostrar quantas já estão prontas. Liberar Tocar assim que houver uma pronta. |
| Transporte | Na tela, só o necessário. À esquerda, o nome da música, o artista e as batidas por minuto, como “120 BPM”. No meio exato do painel, Tocar ou Pausar em um botão redondo, com Voltar ao começo de um lado e Próxima do outro, os três só com o desenho. À direita, “A seguir” com o nome da próxima. Embaixo, a barra da música com os tempos nas pontas. Em janela estreita, os botões descem para uma linha só deles. Durante a troca ficam os dois nomes com uma seta entre eles, cada um na cor da sua música, e os artistas. O nome de cada botão, ou o motivo de estar bloqueado, aparece ao passar o mouse e ao chegar com o teclado. Só o motivo de não dar para tocar fica escrito no painel. Para o leitor de tela continuam o estado, o tempo que falta e o tipo da troca e os motivos. Espaço fora dos controles alterna Tocar e Pausar. Voltar ao começo leva a música que toca para o início, tocando ou em pausa. Nos primeiros 3 segundos dela, leva para o início da anterior, então um segundo clique em seguida volta uma música. Durante a troca, leva para o início da que está saindo. Só fica bloqueado antes de a música começar. Próxima tem duas formas: um clique corta para a próxima música na hora, e dois cliques rápidos fazem a transição no próximo compasso. O botão espera até 250 ms pelo segundo clique, com fundo e borda de ação para o primeiro não parecer perdido. Cliques até 500 ms depois do primeiro não trocam de novo. Se o botão for bloqueado durante a espera, nada acontece. Nos 5 segundos antes de uma troca, ele e o botão de tocar da primeira música da fila ficam na cor de ação, mesmo já bloqueados e com redução de movimento. Com o teclado é igual, e segurar Enter conta como uma vez. O nome conta as duas formas: “Próxima. Duas vezes, com transição.” Anunciar mudança de estado, sem ler cada segundo. |
| Cor da música | Cada música recebe uma cor quando entra na Sala e fica com ela até o programa fechar, também ao reordenar, desfazer ou recarregar a página. Só o tom é sorteado, longe do verde de sucesso e do vermelho de erro. A clareza e a força são fixas em `--song-lightness` e `--song-strength`, para todas serem legíveis. Duas músicas adicionadas em seguida têm tons bem diferentes. A cor aparece só na reprodução: na barra e, durante a troca, nos nomes. A fila e os botões não mudam de cor. Ela não faz parte do projeto. |
| Barra da música | Linha fina na cor da música. Durante a troca, a cor da que entra toma o lugar da cor da que sai. Clicar ou arrastar leva a música para aquele ponto, tocando, em pausa ou antes de começar. Durante o arraste o relógio mostra o destino, e o som só pula ao soltar. Esc desiste. Com o foco nela, ← e → andam 5 segundos, Home e End vão às pontas. Ela para 5 segundos antes do fim, para a troca ser ouvida. Durante a troca e nos instantes antes dela, fica parada. O motivo, “Espere a troca terminar para avançar ou voltar.”, aparece ao passar o mouse e ao chegar com o teclado. O leitor de tela lê o ponto quando a pessoa chega à barra ou a move, nunca a cada segundo. |
| Volume do app | Na ponta direita da barra da música, depois do tempo total. Sem barra, ele não aparece. Em repouso, só o ícone. Com o mouse ou o foco, abre em uma pílula com o ícone, a linha e a porcentagem, e os botões do meio não saem do lugar. Em janela estreita, a linha desce para baixo da barra e o ícone fica onde estava. Vai de 0% a 100% de 5 em 5, arrastando ou com as setas. A escala é `60·log10(p)` dB, com 0% em silêncio, porque o ouvido percebe assim passos parecidos: 80% são −5,8 dB e 50%, −18 dB. Clicar no ícone, ou a tecla M com o foco no controle, silencia. Como o ícone anda para a esquerda ao abrir, clicar na porcentagem faz o mesmo. No mudo, a linha fica em 0%, uma marca mostra o volume anterior e a dica diz “Tirar do mudo (volta para 80%)”. Mexer na linha tira do mudo e usa o ponto escolhido. Espaço ali não toca nem pausa a Sala. O leitor de tela ouve “Volume, 80%” ou “Mudo (volta para 80%)”. É uma preferência deste computador: não muda o projeto nem entra no desfazer. |
| Barras do som | Atrás de todo o painel, como enfeite: o leitor de tela não as anuncia. Graves à esquerda e agudos à direita, na cor da música. Um tracinho marca o ponto mais alto de cada barra e cai devagar. Na pausa, elas descem e param. Quando a troca começa, as barras da música que sai sobem do chão ao teto em 1 segundo, sem saltos. O espaço de cada uma muda junto com a troca: as da que entra crescem do chão até quase o painel inteiro, e as da que sai encolhem no teto no mesmo ritmo. No meio, as duas têm o mesmo espaço, e elas nunca se tocam. Atrás das palavras as barras e os tracinhos ficam mais fracos, para todo texto manter o contraste de 4,5. Com redução de movimento, ficam paradas em um desenho fixo, com metade no teto e metade no chão durante a troca. Enquanto o som da música ainda não foi medido, o painel fica sem barras. |
| Anel de preparo | Fica antes do tempo, no lugar da transição, até a música ficar pronta. O tempo não sai do lugar quando ele some. Esperando a vez, vazio. Sendo lida, enche de verde a partir do alto. Sem duração conhecida, três pedaços verdes giram e, com redução de movimento, ficam parados. O nome acessível é “Preparando”, com a porcentagem quando ela existe, sem anunciar cada passo. |
| Linha da fila | Linhas separadas só pela divisória, sem faixa colorida. Antes do número fica o botão de tocar aquela música agora, com as mesmas duas formas de Próxima. A dica diz “Tocar agora. Duas vezes, com transição.”, e o leitor de tela ouve também o nome da música. Tocar uma do meio a leva para a frente, e as que estavam antes dela continuam logo depois. Com a música ainda sendo lida, ou durante uma troca, o botão fica bloqueado e a dica diz o motivo. Clicar em uma e logo em outra toca só a última. Quando a linha sai da fila, o foco vai para o botão de tocar da que ficou no lugar. A transição só aparece quando foi escolhida, e leva **àquela música**. Pegar por qualquer parte da linha, menos os botões, arrastando ou segurando parado por 300 ms. No toque, só segurando, porque o dedo que se move rola a lista. A música sai da lista e acompanha o ponteiro pela tela toda, por cima de tudo. Na lista, as outras deslizam em 140 ms e abrem um espaço tracejado onde ela vai entrar. Fora da lista e antes de uma música bloqueada, o espaço volta para a origem e o cursor mostra que ali não dá. Ao soltar, ela desliza em 320 ms até o espaço aberto. Esc, trocar de janela ou a música começar a tocar também a devolvem. Com redução de movimento, tudo muda de lugar de uma vez. Pelo teclado, Tab chega à linha, Enter pega, ↑ e ↓ movem, Enter confirma e Esc cancela. Espaço na linha continua sendo Tocar e Pausar. Linha bloqueada recebe o foco, não sai do lugar e diz o motivo. Anunciar nome e nova posição. A música movida fica fixa, as demais seguem a ordem automática. A linha dela não muda nem diz isso. Remover é a lixeira no fim da linha: tira da fila e mantém o arquivo. Oferecer Desfazer. Preservar a reprodução e a troca em andamento. |
| Já tocaram | Quando a troca termina, a música que saiu vai para o fim da lista, abaixo de uma linha com o texto “Já tocaram”, na ordem em que tocou. A que chega desliza um pouco em 320 ms. Com redução de movimento, aparece de uma vez. Voltar a mixagem devolve as músicas para a fila. O leitor de tela chama as partes de “Fila” e “Já tocaram”. As duas rolam juntas. “Fila · N” conta só as que vêm a seguir. Sem tocadas visíveis, ocultar a divisória e o título. Cada cartão tem uma ação para [colocar a música na fila de novo](#colocar-na-fila-de-novo). |
| Preparo atrasado e falha | Se a próxima ainda não foi lida, usar outra pronta. Se só falta ajustar a velocidade dela, tocá-la na velocidade original com troca de 3 s. Sem opção, a atual baixa até o silêncio nos últimos 3 s. O aviso de que a próxima ainda está sendo lida aparece quando o volume começa a baixar e some quando ela entra. O som volta sozinho. Arquivo que não abre sai da fila. Manter nome, motivo e ações Tentar de novo e Dispensar. |
| Voto | Mostrar o alvo junto de Gostei e Não gostei. Do início da troca até 10 segundos depois, avaliar o par, tipo e duração. Fora dessa janela, avaliar a música. Na negativa durante a troca, oferecer corrigir o alvo para a música. A janela é proposta para avaliação. |

#### Colocar na fila de novo

[#285, PR 2](https://github.com/rmtanaka2308/deejAi/issues/285) · RF-07, RF-10, RF-30 e RF-39. Os cartões seguem os desenhos aprovados em 1280 × 720 e 400 × 700. O que já tocou fica na mixagem.

- **Cartão largo.** Sem número. “Cais · Rui Mar” à esquerda em 14 px, peso normal, duração quando conhecida em `--font-number` e botão na ponta direita, alinhado com a lixeira das músicas futuras. Centralizar na vertical, com 8 px entre itens. Altura mínima de 46 px, recuos de 12 px à esquerda e 4 px à direita, raio de 5 px e 4 px entre cartões.
- **Até 760 px.** Mesma ordem em uma linha, com altura mínima de 42 px e recuos de 8 e 2 px. Deixar nome e artista quebrarem até no meio de uma palavra comprida. Preservar a duração inteira e a coluna do botão à direita, sem rolagem horizontal.
- **Repouso.** Fundo `--surface-panel` a 35% sobre `--surface-base` e borda transparente de 1 px. Usar `--text-secondary` a 78% para nome, artista e ícone, a 72% para duração. Aplicar as misturas a cada cor, sem reduzir a opacidade do cartão inteiro.
- **Botão.** `<button type="button">` com `aria-label="Colocar [música] na fila de novo"`, usando o nome completo. Ícone Lucide `ListPlus` de 20 px, decorativo, em 34 × 34 px. Dica “Colocar na fila de novo” após 250 ms ou imediata no foco.
- **Ponteiro e foco.** Ao apontar o cartão ou focar o botão, usar fundo `--surface-panel`, borda `--border-divider`, nome e artista em `--text-primary` e duração em `--text-secondary` a 90%. No botão, fundo `--surface-raised`, ícone e borda em `--action`. No foco de teclado, acrescentar contorno de 2 px em `--focus` afastado 2 px.
- **Indisponível.** Usar `aria-disabled="true"`, ícone em `--border-control`, cursor de proibido e nenhuma reação ao apontar além da dica com o motivo. Manter no Tab com contorno de foco, vincular o motivo por `aria-describedby` e impedir ativação e arraste.
- **Ativar.** Clique, Enter ou Espaço coloca a música no fim da fila, mesmo vazia, sem iniciar a reprodução. Espaço no botão não pausa a Sala. O botão envia `RoomRequeueSong` com o `songId` da ocorrência tocada, sem `afterId`. A nova entrada segue a ordem automática. Para escolher outro lugar pelo teclado, usar o movimento da linha da fila a partir do foco recebido.

| Durante o arraste | O que aparece |
| --- | --- |
| Pegar | Arrastar pelo corpo do cartão ou segurar por 300 ms, nunca pelo botão. No toque, só segurar, para o gesto de rolar continuar livre. Manter o cartão legível no lugar. Uma cópia em `--surface-raised`, sem botão e oculta do leitor de tela, acompanha o ponteiro. Nunca abrir espaço em “Já tocaram”. |
| Chegar à divisória | Rolar a lista perto da borda superior mesmo se só houver tocadas à vista. Sobre a faixa do título “Já tocaram”, realçar a linha em `--action` e mostrar “Fim da fila”. Abrir um único espaço tracejado em `--border-control` logo **acima** dela, inclusive sem músicas futuras. Soltar ali tem o mesmo efeito do botão. |
| Escolher uma posição | Só as linhas da fila contam para calcular o destino. Entre músicas futuras, deslocar as vizinhas em 140 ms e mostrar o espaço tracejado com “Posição [N]”. Soltar ali indica a música anterior por `afterId` e fixa a posição escolhida. Respeitar o último lugar bloqueado pela troca. |
| Lugar proibido | Sobre a reprodução, antes ou dentro do trecho que já não pode mudar, retirar o espaço e mostrar na cópia o símbolo de proibido e “Aqui a música já está tocando ou vai começar. Solte mais abaixo.” Usar `--warning` e cursor de proibido. Fora da fila ou sobre os cartões de “Já tocaram”, mostrar “Solte na fila, acima da linha.” Uma música vinda da própria fila continua sem poder entrar em “Já tocaram”. Limitar a rolagem automática para baixo ao fim da fila. |
| Soltar ou cancelar | Em destino válido, a cópia desliza até o espaço em 320 ms. Se o destino ficar bloqueado, soltar em lugar proibido, apertar Esc ou trocar de janela, retirar a cópia e o espaço sem alterar a fila. Com `prefers-reduced-motion: reduce`, manter os sinais e fazer os deslocamentos de uma vez. |

**Depois da confirmação da Sala**, ocultar o cartão antigo e mostrar a nova entrada. O trecho já ouvido continua na mixagem salva e exportada. Desfazer devolve o cartão em um passo e Refazer torna a recolocá-lo. Remover a nova entrada também revela a anterior.

Por botão ou arraste, trazer a nova linha à vista e focá-la pelo novo identificador, mesmo que haja nomes iguais. Se já tiver saído da fila, focar o título “Fila”. Anunciar uma vez em `aria-live="polite"` “Coloquei [música] na fila de novo, na posição [N] de [total].” Usar a posição confirmada, contando a partir de 1. Se a música já saiu, omitir a posição. Em caso de recusa, manter o cartão, devolver o foco ao botão de origem e anunciar o motivo informado pela Sala. Cancelar preserva o foco anterior.

### Escolha manual e memória · RF-33 e RF-39

- **Sugestão apagada.** Ao escolher a próxima, mostrar uma única proposta tracejada antes da primeira linha. “A seguir” continua indicando a escolha vigente. A proposta local inclui motivo, tipo e duração. No contexto de edição, Tab aceita quando a sugestão está ativa, Esc dispensa e prosseguir na edição a ignora. Fora desse contexto, Tab navega normalmente. Aceitar e Dispensar também são botões.
- **Aceita, dispensada ou desligada.** Aceitar fixa a música e aplica a troca em um passo de desfazer. Dispensar mantém a fila e impede repetição no mesmo lugar. Retirar proposta vencida imediatamente. Desligar sugestões mantém a ordem automática e a edição à mão, inclusive sem agente.
- **Transição.** Abrir na própria fila. Troca suave reduz uma música enquanto aumenta a outra. Troca de graves passa os sons graves de uma para a outra. Corte seco muda de uma vez e dispensa duração. Exibir segundos, validar o intervalo permitido pelo motor e explicar qualquer limite antes de aplicar. Aplicar reúne os ajustes em uma edição. Cancelar restaura o estado anterior. Aceitar a sugestão do editor aplica tipo e duração juntos.
- **Aprendizado.** Listar as regras confirmadas por votos suficientes, sem autoria, salvas no computador. Contagens incompletas somem ao fechar. Confirmar a remoção de uma regra pelo nome ou de todas pela quantidade, com foco inicial em Cancelar. Após a última, anunciar “Nenhuma regra salva”. Apagar regras preserva músicas e arquivos.

### Assistente IA · RF-09, RF-11, RF-12 e RF-29

O rodapé do Assistente IA usa estilo de terminal (CLI): fundo escuro neutro, tipografia monoespaçada, divisórias finas de 1 px, destaque em terracota/coral, campo de entrada com prefixo `>` entre linhas horizontais e barra discreta de estado embaixo com o modo ativo e atalhos.

| Estado | Comportamento na implementação |
| --- | --- |
| Recolhido | Faixa discreta no rodapé. Com pendência (pensando, proposta ou erro), mostra só a pendência com ponto em destaque; sem pendência, mostra o agente e o modo (em janela estreita, só o agente). Reabrir pelo botão; Esc fecha primeiro a lista de `@` e depois o chat. |
| Não abriu | Quando o chat não pôde ser iniciado, a mesma faixa do rodapé mostra "Assistente IA" apagado, sem botão, e um aviso com triângulo: "O chat não abriu, mas a música continua. Quando puder, feche o deejAi e abra de novo." A frase fica sempre visível, é anunciada uma vez ao leitor de tela e não recebe foco. Cabe em uma linha a partir de 1280 px, e em janela estreita desce para baixo do nome. A Sala continua funcionando. |
| Configurar | Escolher Codex ou Claude Code e conferir instalação e acesso para o escolhido. Orientar instalação ou entrada no próprio agente, depois verificar de novo. Sem crédito ou conexão, explicar a causa e oferecer trocar de agente. A Sala continua disponível. |
| Primeiro pedido | Quadro fino em terracota avisa o que vai ao serviço (e que o áudio fica no computador) antes de enviar. `@` busca músicas e transições da fila sem acento, vincula por UUID, vira texto se o nome for alterado à mão e bloqueia o envio com botão de remover se o item sair da fila. Na Sala não há seleção de trechos. |
| Pensando | Mostra o pedido com prefixo `>` e o indicador girando logo ao enviar, sem interromper o som. Quando o agente tenta de novo sozinho (ex.: sem internet), o aviso substitui o andamento sem empilhar linhas. Parar pedido cancela mudanças pendentes e informa o que já ficou. |
| Aprovar antes | Quadro com borda fina em terracota mostrando antes → depois, quando será ouvido, [prazo para responder](#prazo-para-responder) e ações Aceitar e Recusar. Recusar descarta o rascunho. Se a transição pedida já começou, oferecer a próxima e aguardar confirmação. |
| Aplicar direto | Padrão proposto. Mostra o que mudou com barra lateral fina e quando será ouvido. Botão de ícone Desfazer pedido reverte todas as edições juntas em ambos os modos (ou explica na dica quando outra edição posterior impede desfazer sozinho). Ações imediatas como Próxima não voltam atrás. |
| Limite e aviso | Aviso de uso alto aparece discreto acima do campo enquanto a resposta continua. Quando o limite esgota, mostra o horário de renovação no fuso da pessoa somente quando o agente informa esse dado, sem inventar hora. |

#### Prazo para responder

[#77, PR 5a](https://github.com/rmtanaka2308/deejAi/issues/77) · [ADR 0012, decisões 5 e 7](../adr/0012-pedido-da-ia-com-musica-tocando.md). O som continua. A ordem automática espera enquanto a IA trabalha e enquanto a proposta aguarda resposta. Expiração e conflito liberam a fila e a ordem automática.

- **Proposta aberta (`proposed`).** Na última linha do quadro, após a indicação de quando a mudança será ouvida, colocar “Tempo para responder” e o relógio à esquerda de **Aceitar** e **Recusar**, com 8 px entre os grupos. Se não couberem, deixar o prazo em linha própria acima dos botões. Com o chat recolhido, mostrar “1 proposta · 1:20” na barra. Reabrir mantém o mesmo prazo.
- **Leitura.** Usar `--font-number`, rótulo em 13 px e tempo em 14 px, peso 600, em `--text-primary`. Reservar quatro caracteres para o número, sem quebra, alinhado à direita. De 60 s em diante, minutos e dois algarismos de segundos (“2:00”, “1:20”, “1:00”). Abaixo disso, segundos inteiros (“59 s”, “10 s”, “1 s”). Para o leitor de tela, escrever por extenso as unidades, como “Tempo para responder, 1 minuto e 20 segundos”.
- **Fonte do tempo.** Mostrar os segundos recebidos em `timeLeft`, só em `proposed`. O prazo inicial é o tempo até a próxima troca menos 30 s, limitado a 20–120 s. Na última música, contar até o fim dela. Sem nada tocando, o prazo inicial é de 120 s. A conta é feita uma vez. Pausar, pular, voltar e recolher o chat não reiniciam a contagem. A tela não recalcula o prazo nem decide que a proposta venceu. Aceitar a tempo encerra a contagem, mesmo se a aplicação esperar o fim de um arraste.
- **Últimos 10 s.** De 10 a 1, acrescentar a ampulheta `Hourglass` de 16 px e usar `--warning` no símbolo e no tempo, inclusive na barra recolhida. Reservar o espaço do símbolo desde o início para os botões ficarem parados. Sem pulsar, piscar ou animar os algarismos. Com `prefers-reduced-motion: reduce`, bordas também mudam de imediato. A contagem continua.
- **Anúncios.** Deixar o número consultável em `role="timer"` com `aria-live="off"`, fora da região de anúncios. No `role="status"` do chat (`aria-live="polite"`), incluir “Você tem 1 minuto e 20 segundos para responder.” no anúncio da nova proposta, com o tempo real. Ao entrar nos últimos 10 s, anunciar “Faltam 10 segundos para responder.” uma única vez por `proposalId`. Usar o valor recebido mesmo se saltar de 11 para 9. Se a primeira leitura já estiver nessa faixa, basta o anúncio inicial. Nunca anunciar cada segundo, reler a lista, mudar o foco ou puxar a rolagem a cada atualização.

#### Proposta expirada

Em `expired`, manter o pedido e a resposta no histórico. Substituir o quadro por uma linha com o relógio `Clock` de 16 px em `cli-muted` e texto em `--text-primary`. **“O prazo da proposta acabou. A música avançou e nada foi aplicado.”** Se o app não confirmar que a música avançou, usar “O prazo acabou. A proposta só vale por um tempo porque a música pode avançar. Nada foi aplicado.” Anunciar a linha uma vez e retirar a pendência da barra.

Sem contagem, prévia, botões ou cor de erro. O símbolo de proibido continua reservado para “Proposta recusada” (`declined`) e “Pedido parado” (`stopped`). Se o foco estava em uma ação que sumiu, devolvê-lo ao campo do pedido. Com o chat recolhido, mantê-lo recolhido.

#### Músicas que já começaram

Em `conflict` com `started`, mostrar no lugar da proposta o triângulo de atenção em `--warning` e **“Nada foi aplicado.”** O rascunho já foi descartado. A escolha da pessoa não tem contagem regressiva. Separar os blocos por 8 px.

1. **“Já começaram ou estão prestes a tocar”**. Listar os nomes de `started` na ordem recebida, uma música por linha, com quebra para nomes longos. Preservar ocorrências de mesmo nome pelo `id`. Essas músicas ficam como estão.
2. **“Ainda dá para mudar”**. Quando houver `ApplyRest` (`applyRest` na interface), mostrar só as `changes` recebidas, com a mesma leitura da proposta. Por exemplo, “Maré · 4ª posição → 2ª posição”, com o valor anterior em `cli-muted`, a seta lida como “para” e o novo em `cli-accent`, peso 600. Usar listas com os respectivos títulos como nomes acessíveis. O `rest` é privado do C++. Para oferecer a ação, consultar `problem.actions` sem deduzir o que sobrou pelos nomes ou pelo tamanho da lista.
3. **Escolha no último pedido.** Explicar o custo junto às ações, em 13 px, sem depender de dica. “Aplicar o resto não usa sua cota. Enviar de novo refaz o pedido na IA e usa sua cota.” Associar cada frase ao botão correspondente por `aria-describedby`.

| Situação | Ações, em ordem visual e de Tab |
| --- | --- |
| Ainda há mudanças possíveis | **Aplicar o resto** preenchido em terracota (`cli`), seguido de **Enviar de novo** com contorno (`cliOutline`). O primeiro usa `applyRest` com o `turnId`, sem chamar a IA. O segundo usa `sendAgain`. Nenhuma ação é automática. |
| Todas já começaram ou estão prestes a tocar | Sem `ApplyRest`, substituir o segundo bloco por “Não dá mais para fazer essas mudanças.” Manter só a explicação do reenvio e **Enviar de novo** com contorno. Sem botão desativado, “Refazer pedido” ou “Descartar”. |

Usar botões de pelo menos 34 px de altura, com 8 px entre eles. Se não couberem lado a lado, empilhar na mesma ordem, ocupando a largura disponível. Tab e Shift+Tab percorrem as ações. Enter ou Espaço ativa só o botão em foco. O contorno em `--focus` tem 2 px e afastamento de 2 px. Ao surgir o conflito, anunciar uma vez o motivo, os nomes, o que ainda pode mudar e as opções com o custo, sem tomar o foco de quem escreve. Se o controle em foco sumir, voltar ao campo do pedido. Se a fila mudar de novo e a aplicação entrar em conflito, atualizar o resumo e pedir nova escolha. Quando der certo, mostrar o que entrou e oferecer **Desfazer pedido** em um passo.

### Contraste da Sala

Nos cartões de “Já tocaram”, as misturas em sRGB dão **6,75** para nome, artista e ícone e **5,94** para duração em repouso. Com o cartão em destaque, a duração chega a **7,86** e o ícone a **7,66**.

Pelas misturas sRGB do [tema do chat](../../ui/components/theme.css) e a fórmula WCAG, sobre `cli-surface` o texto principal chega a **14,17**, `cli-muted` a **5,79**, `cli-accent` a **6,56** e `--warning` a **10,75**. No botão preenchido, `--text-on-action` sobre `cli-accent` chega a **7,60**. No fundo do chat, o menor contraste dos textos da conversa é **6,73** para `cli-muted`.

Razões para 1 recalculadas dos tokens atuais pela fórmula WCAG acima. A sugestão usa texto secundário sobre a base sem transparência. A borda tracejada usa a cor de controle. Divisórias são decorativas. O cursor amarelo tem separação escura da onda. O texto escuro sobre a ação azul chega a **10,99**.

| Frente | Base | Painel | Elevada |
| --- | ---: | ---: | ---: |
| Texto principal | 17,07 | 14,78 | 11,45 |
| Texto secundário | 10,83 | 9,38 | 7,26 |
| Borda de controle | 7,18 | 6,21 | 4,81 |
| Ação | 11,42 | 9,89 | 7,66 |
| Erro | 9,24 | 8,00 | 6,20 |
| Atenção | 12,95 | 11,22 | 8,69 |
| Sucesso | 11,78 | 10,20 | 7,91 |
| Foco | 15,87 | 13,74 | 10,65 |
| Onda azul | 10,74 | 9,30 | 7,20 |
| Verde menta | 11,20 | 9,70 | 7,52 |
| Lilás | 9,22 | 7,99 | 6,19 |
| Cor de música, no pior tom | 10,09 | 8,73 | 6,77 |
