# Prova de carga do Tracktion e análise das alternativas

Feito em 2026-12-19, depois do [teste da F0-4](f0-4-audio.md), para Ricardo decidir o motor de áudio. Este documento não adota nenhum motor.

## Resposta curta

- O Tracktion **passa na prova de carga, mas só com um contorno**. Na configuração padrão, mexer em um clipe corta o som de outro clipe que usa o mesmo arquivo. Dividir um clipe cria exatamente essa situação.
- Com `setUsesProxy(false)` nos clipes, não houve corte em nenhuma rodada, com 256 e com 128 amostras.
- Não achamos outro motor de estúdio pronto que sirva para o deejAi. A alternativa real é um motor próprio sobre o JUCE.
- Dois projetos próximos, MAGDA e Anthem, começaram com o Tracktion e depois o retiraram.

**Recomendação de Claude:** começar com o Tracktion, com o modelo do projeto sendo nosso desde o primeiro dia, e com critérios escritos para trocar. Confiança média: o teste favorece o Tracktion, mas a história do MAGDA mostra que a troca pode acontecer.

## Prova de carga

32 faixas, cada uma com EQ, compressor, delay e reverb, em Release, no PC de Ricardo (16 threads). Uma thread de alta prioridade faz o papel da placa de som e pede um bloco por período. Nenhuma placa foi aberta.

As edições acontecem a cada 150 ms em clipes que estão a mais de 3 minutos do ponto que toca. Por isso, elas não podem mudar o que se ouve. Uma quebra no sinal é contada como corte.

| Situação, blocos de 256 (prazo de 5,33 ms) | Mediana | Pior bloco | Blocos com corte |
| --- | --- | --- | --- |
| Só tocando | 0,26 ms | 0,43 ms | 0 de 771 |
| Mover clipe, configuração padrão | 0,26 ms | **4,83 ms** | **50 de 751** |
| Dividir e desfazer, configuração padrão | 0,26 ms | **4,69 ms** | **41 de 754** |
| Mover clipe, com o contorno | 0,26 ms | 0,51 ms | 0 de 1.546 |
| Dividir e desfazer, com o contorno | 0,26 ms | 0,48 ms | 0 de 1.549 |
| Mudar volume | 0,26 ms | 0,67 ms | 0 |
| Pôr e tirar um efeito | 0,26 ms | 0,57 ms | 0 |

- Com blocos de 128 (prazo de 2,67 ms) e o contorno, o pior bloco levou 0,56 ms, sem cortes.
- Nenhum bloco passou do prazo e não houve alocação na thread de áudio que chama o motor. As threads auxiliares do Tracktion não foram observadas.
- Sem efeitos, a mediana cai de 0,26 para 0,11 ms. Isso confirma que os efeitos estavam processando.
- A interface ficou parada no máximo 2,6 ms com o contorno.

### Causa do corte

1. Toda mudança em um clipe liga um temporizador de 600 ms (`AudioClipBase::createNewProxyAsync`).
2. Quando ele dispara, `AudioClipBase::timerCallback` chama `releaseFile` para o arquivo de reprodução. Sem time-stretch, esse é o arquivo original.
3. O arquivo fecha para todos os clipes que o usam. A thread de áudio espera até 3 ms por ele e depois toca silêncio.

Confirmamos com marcações temporárias no código do motor: cada corte veio logo depois de um `releaseFile`. Com um arquivo separado por clipe, os cortes somem. O trecho é igual em `develop` e em `feature/v3.6` nesta data. Não achamos esse defeito relatado no GitHub deles.

O contorno tem um custo: clipes com time-stretch passam a ser esticados em tempo real, e isso **não foi medido**.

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
2. **`setUsesProxy(false)` em todo clipe**, com teste automático para ninguém esquecer.
3. **A prova de carga fica no projeto** e é repetida a cada atualização do motor.
4. **Time-stretch é testado antes da fase 3A**, porque é central para as emendas.

Reabrimos a decisão se acontecer qualquer um destes:

- a prova de carga falhar sem contorno simples;
- passarmos de 5 correções locais no código do Tracktion;
- o time-stretch em tempo real não aguentar as emendas da fase 3.

Se for motor próprio, o [documento do MAGDA](https://github.com/Conceptual-Machines/magda-core/blob/main/docs/architecture/native-engine.md) é a melhor referência que achamos. A ideia central é nunca editar o que a thread de áudio lê: monta-se uma versão nova e troca-se inteira.

## O que não foi verificado

1. Time-stretch em tempo real, sozinho ou sob carga.
2. Carga com a placa de som real, por tempo longo ou em PCs mais fracos.
3. Estalos ao editar o clipe que está tocando. A prova só edita clipes distantes.
4. As alternativas foram avaliadas por documentação e código, sem instalar.

## Como repetir

O teste só existe com a opção `DEEJAI_TEST_TRACKTION` ligada. Leva de 20 a 45 s:

```powershell
cmake -S . -B out/te -G Ninja -DCMAKE_BUILD_TYPE=Release -DDEEJAI_TEST_TRACKTION=ON
cmake --build out/te --target load_probe
.\out\te\probes\load_probe.exe 256 32 4 shared    # configuração padrão
.\out\te\probes\load_probe.exe 256 32 4 noproxy   # com o contorno
```

Argumentos: tamanho do bloco, faixas, segundos por etapa e modo (`shared`, `separate`, `noproxy` ou `noeffects`). Dados: [f0-4-carga.json](dados/f0-4-carga.json).
