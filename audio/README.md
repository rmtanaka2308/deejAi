# Reprodução de clipes

O `PlaybackEngine` recebe retratos válidos do `CommandBus`. O `Edit` é descartável. A sincronização usa UUIDs e conserva faixas e clipes que continuam no projeto. O histórico do Tracktion é descartado a cada aplicação. Nenhuma mudança volta ao modelo.

## Uso e threads

- Na thread de mensagens, construa o motor com uma função que converte o caminho do projeto em caminho absoluto e com o tamanho do bloco. Chame `apply`, `prepare`, deixe o JUCE processar as mensagens de preparação e use `seek` (amostras), `play`, `pause` e `stop`. O dispositivo é hospedado e não abre placa de som.
- Só `process` roda na thread de áudio. Entregue dois canais com um bloco cada. Aqueça o dispositivo antes de abrir a saída. Edições do mesmo projeto chegam por `apply` na thread de mensagens durante a reprodução. Interrompa os callbacks antes de trocar projeto ou taxa, preparar novamente ou destruir o motor.
- `render(início, quantidade)` usa amostras, com o transporte parado. Devolve dois canais por meio de um WAV temporário de 32 bits. É um recurso síncrono para testes.
- Se o Tracktion rejeitar uma mudança e `apply` lançar uma exceção, interrompa os callbacks. A próxima aplicação remonta o `Edit` e exige nova preparação.

## Transporte

`position()` pode ser lida em qualquer thread enquanto o motor existir. Uma única leitura atômica devolve o estado (`playing`, `paused` ou `stopped`) e a próxima amostra a ser ouvida. Um salto já aparece nessa leitura antes de sair som. O bloco só confirma a nova posição se o pedido continuar válido e o Tracktion já tiver saltado. Chegar ao destino por acaso, antes de o Tracktion receber o pedido, não conta: o som antigo segue até o salto de verdade, e a posição espera no destino. Na troca de mídia, `apply` usa esse mesmo cursor depois de retirar o contexto antigo. Assim o destino continua disponível mesmo que o Tracktion já tenha consumido o pedido e ainda não tenha atualizado a posição (#84).

O som sai 60 amostras (1,25 ms a 48 kHz) depois de o grafo produzi-lo, por causa do [limitador do master](#limitador-do-master). A posição já desconta esse atraso. Tocar, pausar, saltar e editar são ouvidos esse tempo depois, sem perder nem repetir som. Ao pausar, o que está no limitador ainda sai antes da cauda, então a pausa guarda a amostra seguinte a ele. Só se a placa de som sumir essas 60 amostras não são ouvidas.

`pause()` mantém a próxima amostra. `play()` retoma dali. `stop()` volta a zero, inclusive depois de uma pausa. Saltar com a reprodução parada ou pausada só muda a posição. O intervalo vai de zero a 48 horas e, depois do último clipe, o transporte continua em silêncio. Esses controles não alteram o projeto nem o histórico.

O motor publica a pausa ou a parada antes de parar o cursor do Tracktion. Na troca de mídia ativa, suspende o avanço antes de liberar o contexto. Se os nós devolverem silêncio nesse intervalo, o bloco termina com a cauda do som anterior sem avançar a música. Cada retomada recebe um número no mesmo valor atômico, para distinguir o bloco antigo mesmo quando a pausa e a retomada acontecem antes de ele terminar.

A transição linear dura cerca de 4 ms (192 amostras a 48 kHz). Na saída, o último valor de cada canal cai até zero. A entrada de cada voz usa a rampa complementar a partir da amostra pedida. A cauda não consome tempo da música e continua mesmo se o próximo bloco já estiver fora dos clipes. Outro salto reinicia a transição do último valor que saiu. O grafo permanece preparado entre pausas para evitar liberar nós nas threads de áudio.

O [patch 0002](../third_party/tracktion/patches/0002-transporte-hospedado.patch) entrega a posição efetiva do bloco e permite substituir o fade de 40 amostras do `WaveNodeRealTime`. Na saída da mistura já seria tarde para recuperar o primeiro ataque. Só o nosso motor hospedado usa essa opção. O nó reserva espaço na preparação e lê duas amostras anteriores no mesmo acesso. O início do clipe e ataques após silêncio entram inteiros. Sobre um som contínuo, o motor estima um impulso isolado pela diferença entre a primeira amostra e a média das vizinhas. Preserva a diferença quando ela supera quatro vezes a variação local. Essa estimativa não identifica todo tipo de ataque musical.

**Salto logo depois de uma edição.** O Tracktion só monta o grafo novo na próxima volta da thread de mensagens, e abre os arquivos novos em outra thread depois disso. Sem esperar, um salto para uma música recém-colocada começaria em silêncio. Por isso o primeiro `seek` depois de um `apply` abre o arquivo do destino e monta o grafo ali mesmo, na thread de mensagens, antes de pedir o salto. A thread de áudio só troca de grafo, como em qualquer edição. O corte seco da Sala depende disso.

No teste com seno de 125 Hz, pico de 0,5 e salto entre fases opostas, o maior degrau natural é 0,00818. Com 40 amostras o salto chegou a 0,0250. Com 4 ms ficou em 0,00698, abaixo do limite de 0,01227 (1,5 vez o natural), e a rampa termina dentro de um bloco de 256 amostras a 48 kHz. O teste com blocos de 64 cobre a continuação da rampa.

## Sessão no app

A `PlaybackSession` liga o motor ao barramento: aplica uma cópia do projeto a cada mudança, sempre na thread de mensagens, e abre a saída padrão com o `AudioOutput`. Ela implementa o `Transport` de `core/`, que a ponte do contrato usa para tocar, pausar, parar, saltar e ler o estado. Sem placa de som, recusa tocar e informa `outputReady` falso até uma placa aparecer. Se o motor rejeitar um retrato, ela fecha a saída, como o motor pede, e a reabre quando um retrato seguinte for aceito. O projeto não pode ser trocado enquanto a sessão existir.

Ela repassa ao motor a função `FindStretched`, das [músicas em outra velocidade](#músicas-em-outra-velocidade). Quando essa função tiver respostas novas para o mesmo projeto, chame `stretchedChanged()`, uma vez para todos os arquivos que ficaram prontos juntos.

Para trocar de projeto com o app aberto, chame `fadeOut()` e só destrua a sessão no retorno. Fechar a placa no meio do som corta a onda e dá um estalo. A pausa desce o som em 4 ms, mas a placa ainda guarda o que já recebeu. Por isso o `AudioOutput` conta, na thread de áudio, quantas amostras de silêncio entregou desde o pedido, e o retorno vem quando elas cobrem a latência da placa. A conta usa só números atômicos, e com som ela para na última amostra de cada bloco. Se a placa parar de pedir som, o retorno vem depois de 1 segundo. Sem placa, vem na hora. Depois de `fadeOut()`, tocar é recusado.

`setVolume(volumeDb, muted)` muda o quanto a pessoa ouve o app, de −120 dB (silêncio exato) a 0 dB (o som do projeto como ele é). Não é o volume da faixa nem o do master: o ganho age na saída, depois do limitador, então não muda o projeto, o desfazer nem o que `render` devolve. Mudo é silêncio, e quem chama guarda o volume para voltar. Chame na thread de mensagens. O valor chega à thread de áudio por um atômico, e ela vai até ele em uma rampa de cerca de 20 ms, sem estalo. A sessão guarda o valor e o reaplica quando a saída é refeita. Uma sessão nova começa em 0 dB: o app passa o volume das preferências a cada projeto que abre (`Preferences::applyVolumeTo`).

## Mídia

O resolvedor entrega um caminho absoluto. A conversão para o JUCE usa UTF-8. WAV ausente, ilegível ou fora da taxa do projeto deixa em silêncio só os clipes afetados. Consulte `mediaStatus(id)`.

O motor confere os arquivos ao abrir um projeto, mudar a taxa ou a lista de mídias e receber um aviso em `apply(retrato, ids)`. Durante um arraste com a mesma lista, reutiliza inclusive os diagnósticos de arquivos ausentes. Avise quando um arquivo for substituído ou voltar a existir.

UUIDs que apontam para o mesmo caminho compartilham o conteúdo em disco, mesmo se declararem hashes diferentes. Adicionar ou remover outro UUID para um arquivo que não mudou não invalida o leitor nem interrompe o som. Alterar o hash de um UUID já existente, a data ou o estado (como passar de não-pronto para pronto) detectados na conferência, ou enviar um aviso explícito para qualquer desses UUIDs, invalida o leitor uma vez por aplicação e recria os clipes ligados a esse arquivo, atualizando duração, formato e canais (inclusive mono↔estéreo com o motor preparado e parado). A ordem da lista não importa.

**Quando a mudança interrompe o som.** Trocar o conteúdo de um arquivo que está soando, ou tirar da lista a mídia dele, libera o contexto de forma síncrona e o recria na mesma posição. Uma interrupção audível nessa troca é esperada. Para uma mídia que não está soando, o grafo continua, e a música atual sai inteira, amostra por amostra. O mesmo vale para mudar, pôr e tirar os clipes e as faixas dela. Essas edições trocam o grafo com o som tocando, e o [patch 0003](../third_party/tracktion/patches/0003-troca-de-grafo-sem-perder-bloco.patch) impede que a troca engula um bloco.

- “Está soando” é o cursor estar entre o primeiro e o último lugar em que o arquivo toca, contando também os de antes da edição, porque o grafo antigo pode ainda existir.
- Um arquivo trocado no mesmo caminho conta como soando 2 s antes. Ele é reaberto durante o `apply`, e montar o grafo novo já levou 0,8 s com 202 faixas (ADR 0009).
- Um arquivo removido não precisa dessa folga. Ele fica aberto enquanto algum grafo o usa, então uma música que começa no meio do `apply` toca até o grafo novo entrar.
- Com o som parado ou pausado, qualquer arquivo trocado ou removido que tenha clipe recria o contexto.

### Músicas em outra velocidade

O motor não estica nem conhece o cache. Quem o usa passa no construtor uma função `FindStretched(mídia, velocidade)`, que devolve o caminho do arquivo e um `inUse`, ou nada enquanto ele não está pronto. O `apply` a chama uma vez para cada música e velocidade dos clipes, então ela responde de memória. Um caminho nunca recebe outro áudio depois.

`stretched()` informa o estado de cada música e velocidade no último `apply`. Só `ready` toca:

| Estado | O que houve |
| --- | --- |
| `ready` | Toca |
| `missing` | Ainda não está pronta, ou o arquivo não existe |
| `unreadable` | O arquivo está danificado |
| `wrongRate` | A taxa não é a do projeto |
| `tooShort` | O arquivo tem menos áudio do que a música inteira teria nessa velocidade, pela conta de `heardRange` |

Quando um arquivo fica pronto, chame `apply` de novo com o mesmo retrato. A música entra no lugar certo, também com o som tocando. Mudar a velocidade da música que está soando não deixa buraco: em uma amostra sai o som de uma velocidade, e na seguinte o da outra, com o degrau que qualquer edição sob o cursor tem.

**Quem segura o arquivo.** `inUse` diz que o arquivo está em uso, e é o que impede o cache de apagá-lo. O motor guarda uma cópia até fechar o arquivo e a solta na thread de mensagens, nunca na de áudio.

**Quando ele fecha.** O Tracktion abre e fecha os arquivos nas threads dele, e guarda o grafo anterior até chegar outro. Por isso, 500 ms depois da última edição, se algum arquivo ficou sem clipe, o motor monta o mesmo grafo mais uma vez, o que não muda o som. O Tracktion fecha o arquivo pelo menos 2 s depois da última leitura, e o motor confere a cada 500 ms. Sem arquivo para fechar, ele não refaz o grafo por conta própria. Edições seguidas, `prepare` e a troca de projeto ou de taxa recomeçam a contagem. O grafo antigo só sai com a saída de som rodando. Sem ela, o arquivo espera e o motor tenta de novo a cada 5 s. Destruir o motor fecha tudo.

**Memória.** Cada arquivo com clipe no projeto fica mapeado inteiro, mesmo depois de a música tocar. O sistema pode retomar essa memória quando precisar. O espaço em disco, porém, continua preso: cerca de 1,4 GB por hora de música esticada (ADR 0009). O que sai do projeto não se acumula.

## Regras de áudio

O motor desliga o corte por CPU do Tracktion com `setCpuLimitBeforeMuting(1.0)`. O JUCE limita a carga medida a 1,0 e o Tracktion só corta acima do limite. Assim, um pico não descarta outro bloco nem congela a posição. Com sobrecarga contínua, o processamento ainda pode perder prazos e causar estalos na saída. O teste `[cpu]` força a saturação e confere o relógio, a posição e o sinal.

O início é `round(batida × 60 × taxa / BPM)`, com meia amostra arredondada para a frente. Duração e deslocamento na fonte são inteiros. Cada início vem da posição absoluta no retrato, sem somar intervalos arredondados. Os cortes já chegam ajustados pelo comando, com a parte direita na amostra em que a esquerda termina. O compasso organiza os tempos e não altera essa conversão. O Tracktion limita a linha do tempo a 48 horas. O motor rejeita clipes além desse limite antes de alterar o projeto.

**Clipe com outra velocidade.** Toca um arquivo já esticado, e não o original. Sem esse arquivo, só o clipe fica em silêncio, porque na velocidade original ele sairia do tempo. Veja [Músicas em outra velocidade](#músicas-em-outra-velocidade).

Onde um clipe começa e termina sai de `startSample` e `heardRange`, em `core/ClipTime.h`. A duração não é arredondada sozinha, e sim as duas bordas: de `round(início ÷ speed)` até `round(fim ÷ speed)`, em amostras da música esticada. Assim as partes de um clipe dividido se emendam exatamente.

A função `effectiveFades` em `core` calcula os fades lineares em amostras. Se a soma ocupar ou ultrapassar o clipe, preserva a proporção, arredonda a entrada e atribui o restante à saída. Os valores em batidas persistidos ficam intactos.

Clipes sobrepostos se somam, inclusive na mesma faixa. Dos efeitos do modelo, só o EQ de três bandas (`eq3`) toca, nas faixas e no master. Pan, mudo, solo, barramentos, roteamento e os outros efeitos ainda não participam da reprodução. Esticamento, ajuste automático de andamento e tom, loop, crossfade automático e proxies ficam desligados.

### Volume da faixa e do master

Na reprodução e na renderização, o ganho da faixa multiplica a soma dos clipes dela. O ganho do master multiplica a soma das faixas. Cada estágio soma em dB o volume fixo e a curva, se houver, e converte o total em `10^(dB/20)`. Se o volume fixo ou a curva estiver em −120 dB, o silêncio é exato, mesmo com ganho positivo no outro. Uma faixa em −6 dB e o master em −3 dB dão −9 dB. Os valores positivos podem levar a mistura acima do máximo da saída. O limitador do master segura o excesso.

O grafo usa uma instância de `PlaybackGain` por faixa e outra no master. O controle de volume nativo do Tracktion trabalha com a posição do fader e suaviza o ganho por 15 ms. Isso deslocaria os pontos da curva, que é uma reta em dB. Por isso o motor controla o ganho diretamente e deixa o controle nativo do master em 0 dB.

A curva é lida por amostra em `automationAt` (`AutomationLine.h`). A cada trecho reto, a posição vem de novo da amostra absoluta e uma busca binária acha o trecho. Assim o erro não cresce ao longo da música, e uma curva longa não é percorrida a cada bloco. A função devolve a reta na unidade do parâmetro. Quem a chama decide como transformá-la em som, para que outras curvas possam usá-la.

O andamento vem da sequência que o Tracktion está tocando, e não do retrato. O Tracktion troca essa sequência entre blocos, com a trava dele, e no bloco seguinte leva o cursor para a mesma batida. Com uma cópia nossa, a curva poderia usar o andamento novo com o cursor ainda no lugar antigo.

`apply` monta na thread de mensagens uma cópia imutável com o volume, os EQs e as curvas do canal, só quando algum deles mudou. O `AudioHandoff` a entrega por um ponteiro atômico, sem lock e sem remontar o grafo:

1. O áudio anuncia a cópia que vai ler e confere se ela ainda é a atual. Se não for, tenta de novo com a nova.
2. A thread de mensagens troca a cópia atual e só depois olha o anúncio. Libera as antigas, menos a anunciada, que espera o próximo `apply`.

Como esses acessos têm uma ordem única, ou o áudio vê a troca, ou a thread de mensagens vê o anúncio. A cópia em uso nunca é liberada, e quem libera nunca é o áudio. Isso não depende de o áudio estar rodando: vale com o transporte parado e com o grafo sendo refeito. Só pode haver um leitor por vez em cada canal, o que o grafo ao vivo garante. A renderização lê a cópia atual direto, porque a thread de mensagens espera por ela.

Durante a reprodução, uma edição que muda o ganho no ponto que está tocando faz uma passagem de 4 ms, do último ganho que saiu até a curva, mesmo que precise de vários blocos. Depois disso o ganho segue a curva exatamente. Uma edição em outro ponto da curva não causa passagem nem recomeça a que está em andamento, para não suavizar um trecho íngreme que foi desenhado assim. Em um salto, o novo ataque já recebe o ganho de destino e o transporte cuida da cauda anterior. A renderização usa a curva desde a primeira amostra e não avança a passagem da reprodução.

### EQ de três bandas

O `eq3` muda o ganho dos graves, dos médios e dos agudos de uma faixa ou do master. Ele age antes do volume, dentro do `PlaybackGain`, então pôr ou tirar um EQ não remonta o grafo. Não atrasa o som, e um EQ em 0 dB devolve as mesmas amostras.

**Filtro.** Cada corte é um `ShelfFilter`, um Butterworth de 8ª ordem. Com `g` sendo o ganho e `w` a frequência dividida pela do corte, a resposta é `|H|² = (g² + w¹⁶) / (1 + w¹⁶)`. Com o grave em −48 dB e o corte em 180 Hz, 60 Hz caem 48 dB, 100 Hz caem 40 dB e 300 Hz ficam iguais. O ganho só decide como as saídas do filtro se misturam. A memória do filtro depende apenas do som, por isso uma curva age na amostra exata e não o perturba.

**Curvas.** O parâmetro é `<id do efeito>.lowGainDb`, `.midGainDb` ou `.highGainDb`. Como no volume, a curva soma em dB ao valor fixo e é lida por amostra em `automationAt`. As frequências de corte não aceitam curva. Os comandos que criam e removem curvas estão em [contract/README.md](../contract/README.md#automação).

**Edições ao vivo.** Uma mudança de ganho ou de corte entra em 20 ms. O ganho anda em linha reta na raiz oitava, que é o que o filtro usa. Em linha reta no próprio ganho, a saída de −48 dB seria tão rápida que os sons perto do corte pulariam de fase e estalariam.

**Memória do filtro.** Nasce na thread de mensagens, no `apply` que traz o EQ, e as cópias seguintes a compartilham pelo id do efeito. O áudio só chega a ela pela cópia que está lendo. Um EQ removido primeiro vai a 0 dB. O áudio avisa quando chegou lá, e um `apply` posterior o tira da lista. A memória é liberada na thread de mensagens, junto com a última cópia que a contém.

**Tempo para se acertar.** Um salto, um play ou uma parada esvaziam o filtro, que precisa ouvir um pouco de som para saber o que é grave. Isso só aparece quando o grave está sendo segurado. Com o corte em 180 Hz e −48 dB, o que escapa de um tom de 50 ou 80 Hz fica 15 dB abaixo do original nos primeiros 5 ms, 27 dB após 10 ms, 40 dB após 20 ms e assenta em 60 ms. Pode soar como um toque grave muito curto e fraco, sem estalo. Quanto mais baixo o corte, maior a demora: com 60 Hz, leva cerca de 100 ms. A troca de um arquivo em uso não esvazia o filtro. A renderização também não sofre com isso, porque o Tracktion toca 0,25 s antes do trecho pedido.

**Amostras inválidas** (NaN, infinito ou acima de +120 dBFS) viram silêncio antes do filtro, que de outro modo nunca as esqueceria.

Custo do bloco inteiro em Release, em um Ryzen 7 3800X, com 256 amostras a 48 kHz (prazo de 5,33 ms). É a mediana de três rodadas de 1.800 blocos:

| Bloco | 2 faixas | 32 faixas |
| --- | --- | --- |
| Sem EQ, antes desta mudança | 0,09 ms | 0,21 ms |
| Sem EQ | 0,09 ms | 0,20 ms |
| Um EQ fixo por faixa, em duas bandas | 0,12 ms | 0,31 ms |
| Um EQ com duas curvas por faixa | 0,13 ms | 0,31 ms |
| Um EQ por faixa, 5 s depois de o som acabar | 0,08 ms | 0,16 ms |

No silêncio, o filtro para de trabalhar assim que se esvazia, então números muito pequenos não o deixam lento.

### Limitador do master

O `MasterLimiter` é o último estágio do som. Ele mantém o pico real (o ponto mais alto da onda, inclusive entre duas amostras) em −1 dBTP ou menos ao tocar, pausar, parar, saltar, trocar mídia e renderizar. É uma proteção fixa, sempre ligada, e não tem relação com o efeito `limiter` do modelo, que a pessoa escolhe. Os dois canais recebem o mesmo ganho, para a imagem estéreo não andar. Som até −1,2 dBTP sai com as mesmas amostras. O teto de −1 dBTP vale para som até 20 kHz; acima disso, perto do limite da taxa de amostragem, o pico pode passar do teto, o que não aparece em música.

| Etapa | Valor | Motivo |
| --- | --- | --- |
| Atraso | 60 amostras (1,25 ms a 48 kHz) | 24 para calcular o pico e 36 para baixar o ganho antes dele |
| Detector | 15 pontos entre cada par de amostras, a partir de 48 vizinhas | Com 32 vizinhas, ruído branco perto do teto passaria dele |
| Alvo | Age a partir de −1,15 dBTP e assenta em −1,4 dBTP | Folga para o erro do detector e para as emendas |
| Espera | 25 ms, um ciclo de 40 Hz | Sem ela, o ganho sobe e desce dentro de cada ciclo do grave e distorce |
| Volta | Constante de 100 ms | Sem degrau que vire estalo |

**Emenda.** O transporte soma a cauda do som antigo antes do limitador, que por isso vê o corte chegando e baixa o ganho a tempo. Para o som novo não sair abafado, `splice` fecha a conta do som antigo: aplica o ganho às 60 amostras que ainda não saíram, começa a cauda no nível em que a última delas será ouvida e volta o ganho a 1. Nos 4 ms da transição, o ganho só olha para a frente, sem espera nem volta lenta. O teto continua garantido, porque depende só do que vem adiante.

**Trabalho por bloco.** O grafo roda uma vez por bloco, não importa quantos saltos cheguem. Cada bloco tem no máximo uma emenda, que custa ao limitador menos de 1 µs.

**Renderização.** Cada `render` usa um limitador próprio e desconta o atraso. Ele não interfere na reprodução nem depende do tamanho do bloco. Dois trechos renderizados separados podem ficar com ganhos diferentes na divisa. A exportação da fase 3A precisa renderizar a música inteira de uma vez ou manter o mesmo limitador entre os trechos.

Amostras inválidas (NaN, infinito ou acima de +120 dBFS) viram silêncio antes do cálculo.

Custo em Release, em um Ryzen 7 3800X, com blocos de 256 amostras a 48 kHz (prazo de 5,33 ms) e 32 faixas sem efeitos, em três rodadas de 1.800 blocos:

| Bloco | Mediana | Pior |
| --- | --- | --- |
| Só o limitador | 0,04 ms | 0,11 ms |
| Tocando sem parar | 0,14 ms | 0,30 ms |
| Com um salto | 0,15 ms | 0,36 ms |
### Verificação na thread de áudio

A medição cobre o callback hospedado e as threads trabalhadoras de áudio do Tracktion (`LockFreeMultiThreadedNodePlayer`) depois do aquecimento, com um arquivo por faixa e dois clipes que compartilham uma fonte, inclusive durante edições no clipe sob o cursor e mudanças de BPM (onde uma descontinuidade audível é inerente à mudança). O caso de muitas faixas lendo o mesmo arquivo está na #40. As travas internas do Tracktion seguem a exceção do ADR 0003. O teste inclui tocar, pausar, parar, saltar, mudar o volume e a curva da faixa e do master, reduzir o ganho no limitador, pôr, mudar e remover um EQ, tocar um clipe esticado e trocar a próxima música, com a mídia dela saindo da lista. Outro teste chama o canal com EQ diretamente e exige zero alocações, liberações, travas e esperas. A volta de um loop dentro do bloco não está coberta e fica para a fase 3A.
