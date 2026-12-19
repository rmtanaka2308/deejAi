# deejAi

Estúdio de música desktop com IA para iniciantes: você edita à mão ou pede em texto, e a IA faz a edição no mesmo projeto. Também terá o modo sala, em que um grupo vota no tema e a IA faz de DJ.

Projeto pessoal, sem fins lucrativos, em fase de planejamento: ainda não há app para instalar.

## Base técnica

- Motor de áudio em C++ com JUCE
- Interface em React dentro do WebView do JUCE
- Windows primeiro, depois Linux e macOS
- IA pela assinatura que o usuário já tem (Claude Code ou Codex), com as ferramentas do estúdio via MCP

## Documentação

- [Documento de engenharia](docs/engenharia.md): requisitos, arquitetura, fases e decisões em aberto. É a versão oficial.
- [Plano das fases 0 e 1](docs/plano-fases-0-e-1.md): escolhas técnicas e tarefas, aprovado.
- [Comparativo com projetos similares](docs/comparativo.md)
- [Regras para agentes](AGENTS.md): papéis, fluxo de trabalho e padrões de código.
- [Decisões de arquitetura](docs/adr/README.md)
- [Dependências de terceiros](THIRD_PARTY.md)

## Licença

[GNU AGPLv3](LICENSE).
