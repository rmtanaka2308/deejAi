# Plano das fases 0 e 1

- Estado: aprovado por Ricardo em 2026-12-19. Fase 0 encerrada e fase 1 liberada por ele no mesmo dia
- Data: 2026-12-19

Cada tarefa vira uma issue e as escolhas técnicas viram registros em [adr](adr/README.md).

## Escolhas técnicas

| Tema | Escolha | Por quê |
| --- | --- | --- |
| Framework | JUCE 9.0.7, sob AGPLv3, no lugar do JUCE 8 | A linha 8 só recebe correções de segurança. A 9 tem pacote TypeScript oficial para o WebView e mais proteção contra arquivos de áudio malformados |
| Linguagem e compilador | C++20, MSVC 2022 no Windows, Clang no Linux | Suportados pelo JUCE 9. O Clang no Linux permite usar o RealtimeSanitizer |
| Build | CMake com presets e Ninja | O mesmo comando no PC, na CI e para os agentes |
| Dependências C++ | vcpkg em modo manifesto, com versão fixada | FFmpeg com MP3 (LAME) no Windows e no Linux sem compilar à mão |
| Testes C++ | Catch2 | Simples e bem conhecido pelos agentes |
| Interface | React, TypeScript, Vite e npm | Padrão de mercado; o npm já vem com o Node |
| Testes da interface | Vitest e Playwright, com um motor simulado | Testa a interface sem abrir o app nativo |
| Motor de áudio | Tracktion Engine em commit fixo, com correções nossas ([ADR 0003](adr/0003-tracktion-engine.md)) | Traz pronto o grosso da fase 1 e passou na prova de carga |
| Estado e desfazer | ValueTree e UndoManager do JUCE, escondidos atrás do barramento de comandos | Evita escrever um desfazer próprio e permite trocar depois sem afetar o resto. O UndoManager será configurado para não descartar passos antigos |
| Contrato entre motor e interface | Comandos descritos em JSON Schema, com tipos TypeScript gerados | O servidor MCP da fase 2 reaproveita o mesmo contrato (RF-10) |
| Linha do tempo | Desenhada em canvas; React cuida do resto | Milhares de elementos HTML não ficariam fluidos |

## Fase 0: fundação

| Tarefa | Entrega | Critério de aceite | Quem | Depende de |
| --- | --- | --- | --- | --- |
| F0-1 | Projeto CMake com JUCE, janela e página React no WebView | Um comando compila e abre o app no Windows; React e C++ trocam uma mensagem nos dois sentidos | Codex | – |
| F0-2 | CI no Windows e no Linux | Build, testes e formatação rodam em todo pull request; falha bloqueia a entrada na `main` | Antigravity | F0-1 |
| F0-3 | Teste de risco da linha do tempo | 32 faixas e 500 clipes com forma de onda, dentro do WebView, com zoom e rolagem: 95% dos quadros abaixo de 16,7 ms neste PC | Antigravity | F0-1 |
| F0-4 | Teste de risco do áudio | Toca um WAV; mede latência e falhas com WASAPI compartilhado e exclusivo; a renderização offline do mesmo WAV bate com o original dentro da tolerância; as mesmas medidas, mais as alocações na thread de áudio, feitas com o [Tracktion Engine](comparativo.md) | Codex | F0-1 |
| F0-5 | Tokens e componentes da [proposta C](design/README.md), escolhida por Ricardo | Cores, tipografia, espaçamento e estados documentados, com contraste AA | Codex 6.3 | – |

Se F0-3 falhar, o trabalho para e a decisão de usar React volta para Ricardo.

## Fase 1: estúdio base

| Tarefa | Entrega | Requisitos | Critério de aceite | Quem | Depende de |
| --- | --- | --- | --- | --- | --- |
| F1-0 | Tracktion no build, com as nossas correções | RNF-02, RNF-03, RNF-12 | Compila no Windows e no Linux; uma correção que não encaixa para o build; o corte ao mover ou dividir clipes tem um teste que falha sem a correção; a prova de carga passa sem `setUsesProxy(false)` | Antigravity | F0-4 |
| F1-14 | Teste de risco do time-stretch | RF-17, RNF-03 | Dois trechos com BPMs diferentes tocam juntos: atraso e silêncio na volta do loop medidos, pré-renderizado e em tempo real, com e sem as correções da `feature/v3.6`. Se não servir para emendas, o motor volta para Ricardo | Antigravity | F1-0 |
| F1-1 | Modelo do projeto e barramento de comandos | RF-07 | Aplicar, desfazer e refazer comandos aleatórios volta sempre ao mesmo estado, inclusive acima do limite padrão do UndoManager | Codex | F0-2 |
| F1-2 | Contrato de comandos e ponte com a interface | RF-07 | Comando inválido é recusado com erro claro; os tipos TypeScript são gerados e conferidos na CI | Codex | F1-1 |
| F1-3 | Criar, abrir, salvar, salvar como e autosave | RF-01, RNF-07 | Salvar e reabrir dá o mesmo projeto; uma queda no meio da escrita não corrompe o arquivo | Antigravity | F1-1 |
| F1-4 | Importação por FFmpeg | RF-02 | MP3, FLAC e MP4 importados fora da thread de áudio; arquivo corrompido gera aviso, não queda | Antigravity | F1-1 |
| F1-5 | Reprodução de clipes: do nosso modelo para o Tracktion | RF-03, RNF-02 | Mover, cortar e aplicar fades aparece na renderização offline; depois de comandos aleatórios, o projeto do Tracktion atualizado aos poucos é igual ao montado do zero; nenhuma alocação na thread de áudio depois do aquecimento | Codex | F1-0, F1-1, F1-14 |
| F1-6 | Transporte, loop, metrônomo, BPM e compasso | RF-04 | Loop sem falha na emenda; clipes seguem a regra de mudança de BPM do documento | Codex | F1-5 |
| F1-7 | Mixer, barramentos, master e medidores | RF-05 | Volume, pan, mudo e solo conferidos por medição; rotas circulares são recusadas | Codex | F1-5 |
| F1-8 | Efeitos, usando os do Tracktion quando servirem, e limitador de master | RF-06 | Cada efeito tem teste de resposta; mudar um parâmetro não gera estalo | Codex | F1-7 |
| F1-9 | Exportação em WAV, FLAC e MP3 | RF-08 | O WAV exportado bate com a reprodução dentro da tolerância; projeto inteiro ou só uma região | Antigravity | F1-8 |
| F1-10 | Estrutura da interface e telas de projeto | RF-01, RF-02, RF-08 | Criar, abrir, salvar, importar e exportar pela interface, com erros compreensíveis | Antigravity | F0-5, F1-2, F1-3, F1-4, F1-9 |
| F1-11 | Linha do tempo editável | RF-03, RF-04 | Todas as edições do RF-03 com mouse e teclado, com snap e desfazer | Antigravity | F0-3, F0-5, F1-2, F1-6 |
| F1-12 | Mixer e efeitos na interface | RF-05, RF-06 | Controles e medidores ligados ao motor; opções avançadas escondidas por padrão | Antigravity | F0-5, F1-2, F1-8 |
| F1-13 | Teste de carga e de saída da fase | RNF-01, RNF-03 | 32 faixas com 4 efeitos por 10 minutos sem falhas; o roteiro de saída da fase 1 passa de ponta a ponta | Antigravity | Todas |

## Ordem

1. F0-1, sozinha.
2. F0-2 e F0-3, depois F0-4 e F0-5. **Ponto de decisão:** Ricardo vê os resultados, escolhe entre motor próprio e Tracktion Engine, e libera a fase 1. *Feito em 2026-12-19: Tracktion com correções nossas.*
3. F1-0 e F1-1 em paralelo. Depois F1-14, F1-2, F1-3 e F1-4. O F1-14 vem antes do F1-5 porque pode mudar a escolha do motor.
4. F1-5 a F1-9 no motor, com F1-10 a F1-12 na interface conforme as dependências liberarem.
5. F1-13. **Ponto de decisão:** Ricardo usa o app e encerra a fase 1.

No máximo duas tarefas em paralelo, nunca na mesma área do código.

## O que Ricardo confere à mão

- O som: estalos, reverb, compressor e metrônomo.
- Se um iniciante entende a tela sem explicação.
- A latência com o equipamento de áudio que ele usa.
