# Prova de carga do Tracktion e análise das alternativas

Feito em 2026-12-19, depois do [teste da F0-4](f0-4-audio.md), para o dono do projeto decidir o motor de áudio. Este documento não adota nenhum motor. A decisão veio depois, no [ADR 0003](../adr/0003-tracktion-engine.md).

## Resposta curta

- O Tracktion **passa na prova de carga, mas só com um contorno**. Na configuração padrão, mexer em um clipe corta o som de outro clipe que usa o mesmo arquivo. Dividir um clipe cria exatamente essa situação.
- Com `setUsesProxy(false)` nos clipes, não houve corte em nenhuma rodada, com 256 e com 128 amostras.
- Não achamos outro motor de estúdio pronto que sirva para o deejAi. A alternativa real é um motor próprio sobre o JUCE.
- Dois projetos próximos, MAGDA e Anthem, começaram com o Tracktion e depois o retiraram.

**Recomendação de Claude:** começar com o Tracktion, com o modelo do projeto sendo nosso desde o primeiro dia, e com critérios escritos para trocar. Confiança média: o teste favorece o Tracktion, mas a história do MAGDA mostra que a troca pode acontecer.

## Prova de carga

32 faixas, cada uma com EQ, compressor, delay e reverb, em Release, no PC do dono do projeto (16 threads). Uma thread de alta prioridade faz o papel da placa de som e pede um bloco por período. Nenhuma placa foi aberta.

As edições acontecem a cada 150 ms em clipes que estão a mais de 3 minutos do ponto que toca. Por isso, elas não podem mudar o que se ouve. Uma quebra no sinal é contada como corte.

| Situação, blocos de 256 (prazo de 5,33 ms) | Mediana | Pior bloco | Blocos com corte |
| --- | --- | --- | --- |
| Padrão: só tocando | 0,28 ms | 0,54 ms | 0 de 573 |
| Padrão: mover clipe | 0,29 ms | **4,46 ms** | **40 de 580** |
| Padrão: dividir e desfazer | 0,28 ms | **4,64 ms** | **45 de 579** |
| Contorno: só tocando | 0,28/0,29 ms | 0,59 ms | 0 de 1.147 |
| Contorno: mudar volume | 0,28/0,27 ms | 0,55 ms | 0 de 1.146 |
| Contorno: mover clipe | 0,28/0,27 ms | 0,52 ms | 0 de 1.144 |
| Contorno: dividir e desfazer | 0,28/0,26 ms | 0,46 ms | 0 de 1.146 |
| Contorno: pôr e tirar um efeito | 0,28/0,26 ms | 0,53 ms | 0 de 1.147 |

O contorno foi medido em duas rodadas: a tabela soma os blocos e mostra o pior caso das duas.

- Com blocos de 128 (prazo de 2,67 ms) e o contorno, o pior bloco levou 0,58 ms, sem cortes.
- Nenhum bloco passou do prazo, nenhum período foi perdido e não houve alocação na thread de áudio que chama o motor. As threads auxiliares do Tracktion não foram observadas.
- **Esperas na thread de áudio:** cerca de 145 mil chamadas nas duas etapas com corte, porque ela fica tentando ler o arquivo fechado. Com o contorno apareceram 2 em três rodadas, sem corte. As travas internas do Tracktion continuam lá, cerca de 10 por bloco.
- Sem efeitos, a mediana cai de cerca de 0,27 para 0,11 ms. Isso confirma que os efeitos estavam processando.
- A interface ficou parada no máximo 2,35 ms com o contorno, quase o mesmo que sem nenhuma edição.

### Causa do corte

1. Toda mudança em um clipe liga um temporizador de 600 ms (`AudioClipBase::createNewProxyAsync`).
2. Quando ele dispara, `AudioClipBase::timerCallback` chama `releaseFile` para o arquivo de reprodução e remonta o áudio. Sem time-stretch, esse é o arquivo original. Com time-stretch pré-renderizado, o mesmo pode acontecer entre clipes que dividem o resultado, o que não foi testado.
3. O arquivo fecha para todos os clipes que o usam. A thread de áudio espera até 3 ms por ele e depois toca silêncio.

Confirmamos com marcações temporárias no código do motor: cada corte veio logo depois de um `releaseFile`. Com um arquivo separado por clipe, os cortes somem. O trecho é igual em `develop` e em `feature/v3.6` nesta data. Não achamos esse defeito relatado no GitHub deles.

O contorno tem custos, e por isso preferimos corrigir o motor:

- Clipes com time-stretch ou warp passam a ser esticados em tempo real, e isso **não foi medido**.
- A leitura troca de caminho (`WaveNodeRealTime`) e não espera nada: se o arquivo não estiver pronto, toca silêncio.
- Ligar efeitos de clipe (`enableEffects`) desfaz o contorno. `EditRole::proxiesDisabled` é uma trava mais firme.

## Saúde do Tracktion

| Ponto | O que encontramos |
| --- | --- |
| Atividade | 426 commits em 2026, contra 117 em 2025. Quase tudo vem de três pessoas |
| Versões | A última marcada é a 3.2.0, de maio de 2025. É preciso fixar um commit |
| Correções | 51 issues abertas. Nas 60 fechadas listadas primeiro, a mediana foi de 9 dias |
| Contribuição | Não aceita pull requests de fora. Um defeito nosso vira relato ou correção local |
| Time-stretch | Ponto fraco hoje: atraso e silêncio na volta do loop ([#474](https://github.com/Tracktion/tracktion_engine/issues/474)). Parte das correções está na `feature/v3.6` |
| Exportação | WAV e FLAC prontos. MP3 exige o LAME ou o FFmpeg à parte |
| Efeitos da RF-06 | EQ, compressor, reverb, delay e passa-alta/baixa. O limitador é o próprio compressor, então um limitador de master de verdade fica por nossa conta (o JUCE tem um) |
| Licença | GPLv3 ou comercial. Serve para o deejAi, que é AGPLv3 |

## Quem já tentou

| Projeto | O que aconteceu |
| --- | --- |
| [MAGDA](https://github.com/Conceptual-Machines/magda-core) | Estúdio com chat de IA, em C++ e JUCE. Lançou com o Tracktion e o trocou por motor próprio entre julho e novembro de 2026 ([épico](https://github.com/Conceptual-Machines/magda-core/issues/1882)). Cita estalos ao remontar o áudio e problemas para manter dois modelos iguais |
| [Anthem](https://github.com/anthem-audio/anthem) | Retirou o Tracktion em fevereiro de 2024. Usou 2024 e boa parte de 2025 no motor próprio e, segundo o README, ainda não toca clipes de áudio nem tem mixer |
| [Mosh](https://github.com/esanchezharris/Mosh) | Quase o nosso desenho: Tracktion, React em WebView e um barramento único para pessoa e agente. Continua com o Tracktion, com 8 correções locais nele |

O motor do MAGDA tem cerca de 2 MB de código e 2,9 MB de testes. Ele cobre mais do que a nossa fase 1: MIDI, gravação, lançador de clipes e plugins. A troca levou pouco mais de três meses em um projeto que já funcionava.

## Alternativas

| Opção | Serve? | Motivo |
| --- | --- | --- |
| **Tracktion** | Sim | Cobre a fase 1 e boa parte das 3 e 4. Exige contornos e versão fixada |
| **Motor próprio sobre o JUCE** | Sim | Controle total da thread de áudio. O JUCE traz placa de som, formatos, efeitos básicos e VST3, mas não traz clipes, linha do tempo, automação nem time-stretch |
| Motor do MAGDA | Só como referência | GPLv3 e bem documentado, mas depende do modelo interno do MAGDA, e a versão 1.0 ainda está em beta |
| [openDAW](https://github.com/andremichelle/openDAW) | Não | Completo e AGPLv3, mas feito para o navegador. Trocaria o nosso motor em C++ e o caminho para VST3 |
| [Ardour](https://github.com/Ardour/ardour) | Não | O motor é separado da interface, mas não achamos promessa de API estável para outros programas |
| [Zrythm](https://github.com/zrythm/zrythm) | Não | Aplicativo completo em reescrita (2.0 alpha), com Qt |
| LMMS, Audacity, Qtractor | Não | São aplicativos, não bibliotecas. Não avaliamos o código deles |
| [Firewheel](https://github.com/BillyDM/Firewheel) | Não | O próprio README diz que não pretende ser motor de estúdio |
| [Elementary](https://github.com/elemaudio/elementary), miniaudio | Não | São peças para processar ou tocar som. A linha do tempo ficaria por nossa conta |

## Se for Tracktion

1. **O modelo é nosso.** O `projeto.json` e o barramento mandam, e o Tracktion é montado a partir deles. Nada do Tracktion aparece na interface, nas ferramentas da IA ou no arquivo salvo.
2. **O defeito do corte é corrigido no código do motor**, com um teste que falha sem a correção.
3. **A prova de carga fica no projeto** e é repetida a cada atualização do motor.
4. **Time-stretch é testado antes de construir a reprodução de clipes** (tarefa F1-14), porque é central para as emendas.

Reabrimos a decisão se acontecer qualquer um destes:

- a prova de carga falhar sem contorno simples;
- uma correção exigir mudar a base do motor, como a forma de remontar ou agendar o áudio;
- o time-stretch em tempo real não aguentar as emendas da fase 3.

Se for motor próprio, o [documento do MAGDA](https://github.com/Conceptual-Machines/magda-core/blob/main/docs/architecture/native-engine.md) é a melhor referência que achamos. A ideia central é nunca editar o que a thread de áudio lê: monta-se uma versão nova e troca-se inteira.

## Objeção do revisor

O Antigravity reproduziu as medidas, aprovou com ajustes e defendeu o motor próprio com estes argumentos:

- O teste não cobre time-stretch, que é o maior risco para o deejAi.
- As travas do Tracktion exigem uma exceção permanente na RNF-02.
- Manter o nosso modelo e o do Tracktion iguais foi um dos motivos de o MAGDA sair.
- Limitador, MP3, formato do projeto e barramento continuam por nossa conta, então a economia na fase 1 é menor do que parece.

O primeiro ponto mudou o plano: o teste de time-stretch vem antes de construir sobre o motor. Os outros são custos que a decisão aceita.

## O que não foi verificado

1. Time-stretch e warp, sozinhos ou sob carga, e arquivos que não sejam WAV. O deejAi converte tudo para PCM ao importar.
2. Carga com a placa de som real, por tempo longo ou em PCs mais fracos.
3. Estalos ao editar o clipe que está tocando. A prova só edita clipes distantes.
4. As alternativas foram avaliadas por documentação e código, sem instalar.

## Medida após o patch 0001 (F1-0)

Com o patch [0001-evita-releasefile-sem-mudanca.patch](../../third_party/tracktion/patches/0001-evita-releasefile-sem-mudanca.patch) (sem `setUsesProxy(false)`), uma rodada de `load_probe 256 32 3 shared` em Release saiu com código `0` (`ok: true`, `passed: true`), com a máquina livre:

| Etapa (blocos de 256, modo `shared`) | Mediana | Pior bloco | Blocos com corte | Esperas (`waits`) |
| --- | --- | --- | --- | --- |
| só tocando | 0,26 ms | 0,54 ms | 0 de 582 | 0 |
| mudar volume | 0,25 ms | 0,54 ms | 0 de 587 | 0 |
| mover clipe | 0,25 ms | 0,47 ms | 0 de 584 | 0 |
| dividir e desfazer | 0,25 ms | 0,48 ms | 0 de 586 | 0 |
| pôr e tirar um efeito | 0,28 ms | 0,62 ms | 0 de 583 | 0 |

Nenhum bloco passou do prazo (`over_deadline: 0`), nenhum período foi perdido (`missed_periods: 0`), nenhum bloco ficou mudo (`silent_blocks: 0`), não houve esperas (`waits: 0`) nem alocações na thread de áudio observada, e o pior atraso da interface ficou entre 1,44 ms e 2,03 ms (`worst_ui_stall_ms`). As medidas antigas acima foram mantidas como referência.

## Como repetir

O `load_probe` faz parte do build normal (não entra no `ctest`, porque mede tempo real). Leva cerca de 30 s. Sai com 0 se não houver corte nem atraso, 1 se houver e 3 se a rodada não valer:

```powershell
cmake --preset windows-release
cmake --build --preset windows-release --target load_probe --parallel 4
.\out\wr\probes\load_probe.exe 256 32 3 shared    # configuração padrão (com os patches de third_party/tracktion/)
.\out\wr\probes\load_probe.exe 256 32 3 noproxy   # comparação sem proxy
```

Argumentos: tamanho do bloco, faixas, segundos por etapa e modo (`shared`, `separate`, `noproxy` ou `noeffects`). Dados: [f0-4-carga.json](dados/f0-4-carga.json).
