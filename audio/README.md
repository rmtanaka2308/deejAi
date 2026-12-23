# Reprodução de clipes

O `PlaybackEngine` recebe retratos válidos do `CommandBus`. O `Edit` é descartável. A sincronização usa UUIDs e conserva faixas e clipes que continuam no projeto. O histórico do Tracktion é descartado a cada aplicação. Nenhuma mudança volta ao modelo.

## Uso e threads

- Na thread de mensagens, construa o motor com uma função que converte o caminho do projeto em caminho absoluto e com o tamanho do bloco. Chame `apply`, `prepare`, deixe o JUCE processar as mensagens de preparação e use `seek` (amostras), `play`, `pause` e `stop`. O dispositivo é hospedado e não abre placa de som.
- Só `process` roda na thread de áudio. Entregue dois canais com um bloco cada. Aqueça o dispositivo antes de abrir a saída. Edições do mesmo projeto chegam por `apply` na thread de mensagens durante a reprodução. Interrompa os callbacks antes de trocar projeto ou taxa, preparar novamente ou destruir o motor.
- `render(início, quantidade)` usa amostras, com o transporte parado. Devolve dois canais por meio de um WAV temporário de 32 bits. É um recurso síncrono para testes.
- Se o Tracktion rejeitar uma mudança e `apply` lançar uma exceção, interrompa os callbacks. A próxima aplicação remonta o `Edit` e exige nova preparação.

## Transporte

`position()` pode ser lida em qualquer thread enquanto o motor existir. Uma única leitura atômica devolve o estado (`playing`, `paused` ou `stopped`) e a próxima amostra a tocar. Um salto já aparece nessa leitura antes de sair som. O bloco só confirma a nova posição se o pedido continuar válido. Na troca de mídia, `apply` usa esse mesmo cursor depois de retirar o contexto antigo. Assim o destino continua disponível mesmo que o Tracktion já tenha consumido o pedido e ainda não tenha atualizado a posição (#84).

`pause()` mantém a próxima amostra. `play()` retoma dali. `stop()` volta a zero, inclusive depois de uma pausa. Saltar com a reprodução parada ou pausada só muda a posição. O intervalo vai de zero a 48 horas e, depois do último clipe, o transporte continua em silêncio. Esses controles não alteram o projeto nem o histórico.

O motor publica a pausa ou a parada antes de parar o cursor do Tracktion. Na troca de mídia ativa, suspende o avanço antes de liberar o contexto. Se os nós devolverem silêncio nesse intervalo, o bloco termina com a cauda do som anterior sem avançar a música. Cada retomada recebe um número no mesmo valor atômico, para distinguir o bloco antigo mesmo quando a pausa e a retomada acontecem antes de ele terminar.

A transição linear dura cerca de 4 ms (192 amostras a 48 kHz). Na saída, o último valor de cada canal cai até zero. A entrada de cada voz usa a rampa complementar a partir da amostra pedida. A cauda não consome tempo da música e continua mesmo se o próximo bloco já estiver fora dos clipes. Outro salto reinicia a transição do último valor que saiu. O grafo permanece preparado entre pausas para evitar liberar nós nas threads de áudio.

O [patch 0002](../third_party/tracktion/patches/0002-transporte-hospedado.patch) entrega a posição efetiva do bloco e permite substituir o fade de 40 amostras do `WaveNodeRealTime`. Na saída da mistura já seria tarde para recuperar o primeiro ataque. Só o nosso motor hospedado usa essa opção. O nó reserva espaço na preparação e lê duas amostras anteriores no mesmo acesso. O início do clipe e ataques após silêncio entram inteiros. Sobre um som contínuo, o motor estima um impulso isolado pela diferença entre a primeira amostra e a média das vizinhas. Preserva a diferença quando ela supera quatro vezes a variação local. Essa estimativa não identifica todo tipo de ataque musical.

No teste com seno de 125 Hz, pico de 0,5 e salto entre fases opostas, o maior degrau natural é 0,00818. Com 40 amostras o salto chegou a 0,0250. Com 4 ms ficou em 0,00698, abaixo do limite de 0,01227 (1,5 vez o natural), e a rampa termina dentro de um bloco de 256 amostras a 48 kHz. O teste com blocos de 64 cobre a continuação da rampa.

## Sessão no app

A `PlaybackSession` liga o motor ao barramento: aplica uma cópia do projeto a cada mudança, sempre na thread de mensagens, e abre a saída padrão com o `AudioOutput`. Ela implementa o `Transport` de `core/`, que a ponte do contrato usa para tocar, pausar, parar, saltar e ler o estado. Sem placa de som, recusa tocar e informa `outputReady` falso até uma placa aparecer. Se o motor rejeitar um retrato, ela fecha a saída, como o motor pede, e a reabre quando um retrato seguinte for aceito. O projeto não pode ser trocado enquanto a sessão existir.

## Mídia

O resolvedor entrega um caminho absoluto. A conversão para o JUCE usa UTF-8. WAV ausente, ilegível ou fora da taxa do projeto deixa em silêncio só os clipes afetados. Consulte `mediaStatus(id)`.

O motor confere os arquivos ao abrir um projeto, mudar a taxa ou a lista de mídias e receber um aviso em `apply(retrato, ids)`. Durante um arraste com a mesma lista, reutiliza inclusive os diagnósticos de arquivos ausentes. Avise quando um arquivo for substituído ou voltar a existir.

UUIDs que apontam para o mesmo caminho compartilham o conteúdo em disco, mesmo se declararem hashes diferentes. Adicionar ou remover outro UUID para um arquivo que não mudou não invalida o leitor nem interrompe o som. Alterar o hash de um UUID já existente, a data ou o estado (como passar de não-pronto para pronto) detectados na conferência, ou enviar um aviso explícito para qualquer desses UUIDs, invalida o leitor uma vez por aplicação e recria os clipes ligados a esse arquivo, atualizando duração, formato e canais (inclusive mono↔estéreo com o motor preparado e parado). Quando o arquivo alterado está em uso por um clipe ativo com contexto de reprodução aberto, o motor libera o contexto de forma síncrona antes de tocar no cache e o recria na mesma posição, retomando o transporte se estava tocando; uma interrupção audível nessa troca é esperada. A ordem da lista não importa.

## Regras de áudio

O motor desliga o corte por CPU do Tracktion com `setCpuLimitBeforeMuting(1.0)`. O JUCE limita a carga medida a 1,0 e o Tracktion só corta acima do limite. Assim, um pico não descarta outro bloco nem congela a posição. Com sobrecarga contínua, o processamento ainda pode perder prazos e causar estalos na saída. O teste `[cpu]` força a saturação e confere o relógio, a posição e o sinal.

O início é `round(batida × 60 × taxa / BPM)`, com meia amostra arredondada para a frente. Duração e deslocamento na fonte são inteiros. Cada início vem da posição absoluta no retrato, sem somar intervalos arredondados. Os cortes já chegam ajustados pelo comando, sujeitos à grade de 10⁻⁹ batida do modelo. O compasso organiza os tempos e não altera essa conversão. O Tracktion limita a linha do tempo a 48 horas. O motor rejeita clipes além desse limite antes de alterar o projeto.

A função `effectiveFades` em `core` calcula os fades lineares em amostras. Se a soma ocupar ou ultrapassar o clipe, preserva a proporção, arredonda a entrada e atribui o restante à saída. Os valores em batidas persistidos ficam intactos.

Clipes sobrepostos se somam, inclusive na mesma faixa. Pan, mudo, solo, barramentos, roteamento e efeitos do modelo ainda não participam da reprodução. Esticamento, ajuste automático de andamento e tom, loop, crossfade automático e proxies ficam desligados.

### Volume da faixa e do master

Na reprodução e na renderização, o ganho da faixa multiplica a soma dos clipes dela. O ganho do master multiplica a soma das faixas. Cada estágio soma em dB o volume fixo e a curva, se houver, e converte o total em `10^(dB/20)`. Se o volume fixo ou a curva estiver em −120 dB, o silêncio é exato, mesmo com ganho positivo no outro. Uma faixa em −6 dB e o master em −3 dB dão −9 dB. Os valores positivos podem levar a mistura acima do máximo da saída. Ainda não há limitador.

O grafo usa uma instância de `PlaybackGain` por faixa e outra no master. O controle de volume nativo do Tracktion trabalha com a posição do fader e suaviza o ganho por 15 ms. Isso deslocaria os pontos da curva, que é uma reta em dB. Por isso o motor controla o ganho diretamente e deixa o controle nativo do master em 0 dB.

A curva é lida por amostra em `automationAt` (`AutomationLine.h`). A cada trecho reto, a posição vem de novo da amostra absoluta e uma busca binária acha o trecho. Assim o erro não cresce ao longo da música, e uma curva longa não é percorrida a cada bloco. A função devolve a reta na unidade do parâmetro. Quem a chama decide como transformá-la em som, para que outras curvas possam usá-la.

O andamento vem da sequência que o Tracktion está tocando, e não do retrato. O Tracktion troca essa sequência entre blocos, com a trava dele, e no bloco seguinte leva o cursor para a mesma batida. Com uma cópia nossa, a curva poderia usar o andamento novo com o cursor ainda no lugar antigo.

`apply` monta na thread de mensagens uma cópia imutável com o volume fixo e a curva do canal, só quando algum dos dois mudou. O `AudioHandoff` a entrega por um ponteiro atômico, sem lock e sem remontar o grafo:

1. O áudio anuncia a cópia que vai ler e confere se ela ainda é a atual. Se não for, tenta de novo com a nova.
2. A thread de mensagens troca a cópia atual e só depois olha o anúncio. Libera as antigas, menos a anunciada, que espera o próximo `apply`.

Como esses acessos têm uma ordem única, ou o áudio vê a troca, ou a thread de mensagens vê o anúncio. A cópia em uso nunca é liberada, e quem libera nunca é o áudio. Isso não depende de o áudio estar rodando: vale com o transporte parado e com o grafo sendo refeito. Só pode haver um leitor por vez em cada canal, o que o grafo ao vivo garante. A renderização lê a cópia atual direto, porque a thread de mensagens espera por ela.

Durante a reprodução, uma edição que muda o ganho no ponto que está tocando faz uma passagem de 4 ms, do último ganho que saiu até a curva, mesmo que precise de vários blocos. Depois disso o ganho segue a curva exatamente. Uma edição em outro ponto da curva não causa passagem nem recomeça a que está em andamento, para não suavizar um trecho íngreme que foi desenhado assim. Em um salto, o novo ataque já recebe o ganho de destino e o transporte cuida da cauda anterior. A renderização usa a curva desde a primeira amostra e não avança a passagem da reprodução.

### Verificação na thread de áudio

A medição cobre o callback hospedado e as threads trabalhadoras de áudio do Tracktion (`LockFreeMultiThreadedNodePlayer`) depois do aquecimento, com um arquivo por faixa e dois clipes que compartilham uma fonte, inclusive durante edições no clipe sob o cursor e mudanças de BPM (onde uma descontinuidade audível é inerente à mudança). O caso de muitas faixas lendo o mesmo arquivo está na #40. As travas internas do Tracktion seguem a exceção do ADR 0003. O teste inclui tocar, pausar, parar, saltar e mudar o volume e a curva da faixa e do master. A volta de um loop dentro do bloco não está coberta e fica para a fase 3A.
