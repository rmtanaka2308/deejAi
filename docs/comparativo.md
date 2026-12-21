# Comparativo com projetos similares

Levantamento no GitHub em 2026-12-19. Estrelas e datas são dessa data. As descrições vêm dos READMEs e das páginas dos projetos; nenhum deles foi instalado ou testado.

## Estúdios com IA

| Projeto | Tecnologia | Licença | Estrelas | Como a IA entra | Diferença para o deejAi |
| --- | --- | --- | --- | --- | --- |
| [Synkopa](https://github.com/miskibin/synkopa) | Rust e TypeScript | AGPL-3.0 | 362 | Comando próprio e ferramentas MCP; cada ação é um passo do desfazer | Para quem já conhece o FL Studio. Chat interno e modo DJ são "não objetivos" declarados |
| [Stratawright](https://github.com/Goldwaterfung/Stratawright) | C++20 e Qt 6 | MIT | 143 | Agentes externos (Claude Code, Codex, Cursor) por linha de comando | A conversa acontece fora do app, no terminal |
| [MAGDA](https://github.com/Conceptual-Machines/magda-core) | C++23 e JUCE, motor próprio | GPL-3.0 | 286 | Chat dentro do app que gera e executa comandos | O mais próximo do deejAi. Mira quem já produz (racks, modulação, sessão) |
| [Mosh](https://github.com/esanchezharris/Mosh) | C++, JUCE, Tracktion e React | AGPL-3.0 | 3 | Agente no app, pelo mesmo barramento de comandos da interface | Foco em gerar áudio com IA e em macOS |
| [openDAW](https://github.com/andremichelle/openDAW) | TypeScript e Rust, no navegador | AGPL-3.0 | 2.575 | Declara que nunca vai gerar a música por você | Foco em educação e web, sem IA editando o projeto como centro |
| [ableton-mcp](https://github.com/ahujasid/ableton-mcp) | Python | MIT | 3.601 | MCP que controla o Ableton Live | Depende de um estúdio pago; não é um app próprio |

## Estúdios tradicionais e DJ

| Projeto | Tecnologia | Licença | Estrelas | O que aproveitar |
| --- | --- | --- | --- | --- |
| [LYNX SHARE](https://github.com/Ka1-S/LYNX-SHARE) | C++20 e JUCE 8 | AGPL-3.0 | 1.317 | Um layout "simples" de uma janela só para iniciantes, ao lado dos avançados |
| [Ardour](https://github.com/Ardour/ardour) | C++ | GPL | 5.533 | Referência madura de mixer, rotas e automação |
| [LMMS](https://github.com/LMMS/lmms) | C++ | GPL-2.0 | 10.854 | Referência de fluxo no estilo FL Studio |
| [Mixxx](https://github.com/mixxxdj/mixxx) | C++ | GPL | 7.548 | Referência de sincronia de batida, tom e mixagem de DJ para as fases 3 e 5 |
| [AI DJ Mixing System](https://github.com/kckDeepak/AI-DJ-Mixing-System) | Python | MIT | 69 | Vários critérios para escolher o ponto de transição, com Camelot e blocos de 8 compassos |

## O que isso muda para o deejAi

> Escrito antes de o app passar a ser mais de DJ, em 20/12/2026, e com os números antigos das fases. A conclusão 2 apoia essa mudança: o espaço está nas emendas e na sala, não em mais um estúdio com IA.

1. **IA que controla um estúdio já existe**, até com chat dentro do app (MAGDA e Mosh). Só isso não diferencia o projeto.
2. **O espaço do deejAi é a combinação:** conversa dentro do app, etapas que guiam o iniciante, emendas entre músicas e modo sala. Nenhum projeto acima declara reunir os quatro.
3. **As nossas regras técnicas batem com as dos projetos próximos:** Synkopa também usa AGPL-3.0, ferramentas MCP, um passo de desfazer por ação e thread de áudio sem alocação nem trava.
4. **A IA precisa medir o resultado.** Synkopa e Stratawright devolvem pico, loudness ou análise do áudio ao agente. Isso reforça o `get_mix_report` como parte da fase 2, não como extra.

## Avaliar o Tracktion Engine

[Tracktion Engine](https://github.com/Tracktion/tracktion_engine) é um motor de estúdio em C++20, em formato de módulo JUCE, usado no Waveform. Não tem interface gráfica, o que combina com a nossa em React.

| Critério | Motor próprio (plano atual) | Tracktion Engine |
| --- | --- | --- |
| Clipes, transporte, mixagem, renderização, desfazer | Tudo a escrever | Pronto |
| Automação, time-stretch, sampler, sintetizador, plugins (fases 3 e 4) | A escrever ou integrar | Pronto em grande parte |
| Licença | Nossa | GPLv3 ou posterior, compatível com a AGPLv3 |
| JUCE 9 | Sim | Sim, na versão de desenvolvimento. A última versão marcada é de maio de 2025, então seria preciso fixar um commit |
| Formato do projeto | `projeto.json` nosso | Modelo próprio; exige conversão de e para o nosso |
| Thread de áudio sem alocação (RNF-02) | Controle total | Precisa ser medido |
| Risco principal | Tempo e defeitos de áudio difíceis | Dependência grande, e correções externas não são aceitas pelo GitHub deles |

**Decisão:** a tarefa F0-4 testa o Tracktion Engine com um projeto pequeno e mede latência, alocações na thread de áudio e a adaptação ao nosso barramento de comandos. A escolha do motor fica para o ponto de decisão no fim da fase 0, antes de escrever a fase 1. O barramento continua sendo nosso nos dois casos.

- Estado: o dono do projeto escolheu o Tracktion com correções nossas em 2026-12-19 ([ADR 0003](adr/0003-tracktion-engine.md))
- Análise: [prova de carga e alternativas](relatorios/f0-4-carga.md)
