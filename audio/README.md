# Reprodução de clipes

O `PlaybackEngine` recebe retratos válidos do `CommandBus`. O `Edit` é descartável. A sincronização usa UUIDs e conserva faixas e clipes que continuam no projeto. O histórico do Tracktion é descartado a cada aplicação. Nenhuma mudança volta ao modelo.

## Uso e threads

- Na thread de mensagens, construa o motor com uma função que converte o caminho do projeto em caminho absoluto e com o tamanho do bloco. Chame `apply`, `prepare`, deixe o JUCE processar as mensagens de preparação e use `seek` (amostras), `play` e `stop`. O dispositivo é hospedado e não abre placa de som.
- Só `process` roda na thread de áudio. Entregue dois canais com um bloco cada. Aqueça o dispositivo antes de abrir a saída. Edições do mesmo projeto chegam por `apply` na thread de mensagens durante a reprodução. Interrompa os callbacks antes de trocar projeto ou taxa, preparar novamente ou destruir o motor.
- `render(início, quantidade)` usa amostras, com o transporte parado. Devolve dois canais por meio de um WAV temporário de 32 bits. É um recurso síncrono para testes.
- Se o Tracktion rejeitar uma mudança e `apply` lançar uma exceção, interrompa os callbacks. A próxima aplicação remonta o `Edit` e exige nova preparação.

## Mídia

O resolvedor entrega um caminho absoluto. A conversão para o JUCE usa UTF-8. WAV ausente, ilegível ou fora da taxa do projeto deixa em silêncio só os clipes afetados. Consulte `mediaStatus(id)`.

O motor confere os arquivos ao abrir um projeto, mudar a taxa ou a lista de mídias e receber um aviso em `apply(retrato, ids)`. Durante um arraste com a mesma lista, reutiliza inclusive os diagnósticos de arquivos ausentes. Avise quando um arquivo for substituído ou voltar a existir.

UUIDs que apontam para o mesmo caminho compartilham o conteúdo em disco, mesmo se declararem hashes diferentes. Adicionar ou remover outro UUID para um arquivo que não mudou não invalida o leitor nem interrompe o som. Alterar o hash de um UUID já existente, a data ou o estado (como passar de não-pronto para pronto) detectados na conferência, ou enviar um aviso explícito para qualquer desses UUIDs, invalida o leitor uma vez por aplicação e recria os clipes ligados a esse arquivo, atualizando duração, formato e canais (inclusive mono↔estéreo com o motor preparado e parado). Quando o arquivo alterado está em uso por um clipe ativo com contexto de reprodução aberto, o motor libera o contexto de forma síncrona antes de tocar no cache e o recria na mesma posição, retomando o transporte se estava tocando; uma interrupção audível nessa troca é esperada. A ordem da lista não importa.

## Regras de áudio

O início é `round(batida × 60 × taxa / BPM)`, com meia amostra arredondada para a frente. Duração e deslocamento na fonte são inteiros. Cada início vem da posição absoluta no retrato, sem somar intervalos arredondados. Os cortes já chegam ajustados pelo comando, sujeitos à grade de 10⁻⁹ batida do modelo. O compasso organiza os tempos e não altera essa conversão. O Tracktion limita a linha do tempo a 48 horas. O motor rejeita clipes além desse limite antes de alterar o projeto.

A função `effectiveFades` em `core` calcula os fades lineares em amostras. Se a soma ocupar ou ultrapassar o clipe, preserva a proporção, arredonda a entrada e atribui o restante à saída. Os valores em batidas persistidos ficam intactos.

Clipes sobrepostos se somam, inclusive na mesma faixa. Faixas e master ficam em 0 dB. Mixer, roteamento e efeitos do modelo ainda não participam da reprodução. Esticamento, ajuste automático de andamento e tom, loop, crossfade automático e proxies ficam desligados.

A medição cobre o callback hospedado e as threads trabalhadoras de áudio do Tracktion (`LockFreeMultiThreadedNodePlayer`) depois do aquecimento, com um arquivo por faixa e dois clipes que compartilham uma fonte, inclusive durante edições no clipe sob o cursor e mudanças de BPM (onde uma descontinuidade audível é inerente à mudança). O caso de muitas faixas lendo o mesmo arquivo está na #40. As travas internas do Tracktion seguem a exceção do ADR 0003. O teste não cobre saltos nem a volta do loop (#57).
