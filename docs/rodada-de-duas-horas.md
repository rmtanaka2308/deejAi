# Duas horas de som na Sala

A rodada da [#32](https://github.com/rmtanaka2308/deejAi/issues/32) testa a Sala em tempo real, com músicas geradas pelo programa, 48 kHz e blocos de 256 amostras. A saída de áudio é simulada. A latência do dispositivo físico e a escuta das dez músicas têm roteiros próprios.

## Antes de começar

Combine o horário com o dono do projeto. Reserve um pouco mais de duas horas e pelo menos 4 GB livres no disco dos temporários. Feche compilações, outros testes e programas pesados. Desative a suspensão automática durante a rodada e restaure a configuração no fim.

O programa de teste roda sem privilégios de administrador. A coleta de eventos do Windows (ETW) da #167 pede elevação e fica para a rodada separada com carga controlada.

Compile o alvo `deejai_soak` em Release. No PowerShell, ajuste os caminhos da pasta de build e dos temporários. Use uma pasta nova para cada relatório.

```powershell
$build = 'D:\deejAi-build\32\wr'
$pasta = 'D:\deejAi-build\tmp\sala-' + (Get-Date -Format 'yyyyMMdd-HHmmss')
New-Item -ItemType Directory -Path $pasta -ErrorAction Stop | Out-Null
$env:TEMP = $env:TMP = $pasta
```

## Rodada

```powershell
& "$build\probes\deejai_soak.exe" --seconds 7200 > "$pasta\resultado.json"
```

O progresso aparece no terminal a cada minuto. Para interromper, pressione Ctrl+C uma vez e aguarde a limpeza dos temporários. Encerrar o processo à força pode deixar arquivos para trás.

Confira `$LASTEXITCODE` logo após o comando. O código 0 indica aprovação, 1 indica falha de medição, 2 indica argumentos inválidos e 3 indica que a rodada não terminou. Uma interrupção ou um relatório ausente invalida a rodada. Para o ensaio oficial, mantenha a conferência dos prazos e do silêncio ligada.

## Leitura do relatório

- Confira `completed`, `passed`, `duration_seconds` e `transitions_played`. Um ensaio curto ou sem troca não comprova as duas horas.
- `blocks_over_deadline` conta blocos atrasados e `missed_periods` conta períodos sem entrega entre blocos. Ambos devem ficar em zero. O prazo é de aproximadamente 5,33 ms por bloco. `audio_thread` mostra alocações e liberações, que também devem ficar em zero.
- `longest_silence_ms` registra o maior intervalo abaixo de −60 dBFS. Um intervalo de 20 ms já reprova. Em `non_finite_block` e `peak_exceeded_block`, −1 significa que o defeito não apareceu. Leia também os avisos em `error_notices`.
- `first_silence`, `first_non_finite` e `first_peak` indicam o início do primeiro bloco afetado em minutos e segundos de áudio. `elapsed_seconds` mostra o tempo real desde o início da medição, incluindo atrasos. `song` e `transition_to` identificam a última música e a troca observadas pela Sala. Essa identificação é aproximada no limite da troca, pois a Sala é consultada a cada 20 ms.
- `resources.initial`, `resources.final` e `resources.samples` trazem as duas medidas de memória, além de identificadores do sistema e threads. `memory_bytes` é a memória residente: tudo o que o processo tem na memória física, incluindo os arquivos de áudio que o motor mapeia, então ela cresce conforme a música toca mesmo sem vazamento. `private_bytes` é a memória privada: só o que o processo reservou para si, e é ela que mostra se há vazamento.
- Após dez minutos de aquecimento, o programa compara a mediana de três períodos iguais usando a memória privada. Se `private_bytes` crescer mais de 8 MiB em cada passagem, `growing` indica crescimento persistente e a rodada reprova. Se a memória privada não puder ser lida ou faltarem medidas num período, a rodada reprova. O aumento inicial de cerca de 9 MiB foi observado nos primeiros 15 s do teste curto. Um pico isolado não basta para acusar crescimento. Confira se `checked` é verdadeiro na rodada longa.

Guarde o relatório com o commit testado e o tipo de rodada, com a máquina livre ou com a carga da #167. Só o dono do projeto decide o encerramento da fase.
