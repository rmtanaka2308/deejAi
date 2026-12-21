# 0008. Análise com Beat This! e libkeyfinder

- Estado: Aceita
- Data: 2026-12-20

## Contexto
A Sala precisa achar a batida, o primeiro tempo do compasso e o tom de cada música sozinha (RF-16, RF-18), em menos de 30 s para 4 minutos de música (RNF-08). Um erro de meia batida estraga a emenda. O [teste da F1-15](../relatorios/f1-15-analise.md) comparou bibliotecas em 18 músicas, com o dono do projeto ouvindo sem saber qual era qual.

## Decisão
1. **Batida, primeiro tempo e BPM:** Beat This! 1.1.0, modelo `final0`, executado em C++ com o ONNX Runtime. O app não leva Python.
2. **Tom:** `libkeyfinder` 2.2.8, com FFTW 3.3.10. O app mostra o tom como sugestão, nunca como certeza. A `libkeyfinder` não informa a confiança; a F1-16 define como estimá-la.
3. **Energia:** calculada por nós, sem dependência nova.
4. As versões exatas, os SHA-256 e as licenças entram em `THIRD_PARTY.md` no pull request que trouxer cada dependência.

## Alternativas
- **Essentia:** errou a batida em uma música e não acha o primeiro tempo. No tom, concordou com a `libkeyfinder` em 15 de 18; nas outras 3, o dono do projeto preferiu a `libkeyfinder` em 2 e nenhuma em 1. Não tem pacote pronto para o MSVC.
- **madmom:** os modelos proíbem uso comercial, o que não combina com a AGPLv3.
- **Beat This! `small0`, de 8 MB:** mudou mais de 25% das batidas em uma música.

## Consequências
- O instalador cresce cerca de 83 MB, quase tudo do modelo. Um arquivo de 83 MB pesa demais para ficar no git; a F1-16 decide como ele chega ao build e à CI.
- O pico de memória medido foi de 1,6 GB e precisa cair antes de a análise rodar com a música tocando.
- Os autores do Beat This! avisam que parte das músicas usadas no treino tem direitos autorais. O código e os pesos são MIT.
- O Beat This! pode marcar metade do andamento e deixar o fim da música sem batidas. O app precisa tratar metade e dobro e completar a contagem nesses trechos.
- A evidência do tom é fraca: poucas músicas e uma pessoa ouvindo. Se o tom errar demais no uso, ele pode ser trocado sem mexer na batida.
- A `libkeyfinder` (GPL-3.0-or-later) e a FFTW (GPL-2.0-or-later) são compatíveis com a AGPLv3, mas a compilação no Linux ainda não foi testada.
