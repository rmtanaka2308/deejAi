# deejAi

Estúdio de música desktop com IA para iniciantes: você edita à mão ou pede em texto, e a IA faz a edição no mesmo projeto. Também tem o modo sala, em que um grupo vota no tema e a IA faz de DJ.

Projeto pessoal, sem fins lucrativos.

## Base técnica

- Motor de áudio em C++ com JUCE
- Interface em React dentro do WebView do JUCE 8
- Linux primeiro, depois Windows e macOS
- IA pela assinatura que o usuário já tem (Claude Code ou Codex), com as ferramentas do estúdio via MCP

## Documentação

O documento de engenharia completo, com requisitos, arquitetura, fases e decisões em aberto, está em [docs/engenharia.md](docs/engenharia.md).

A versão editável fica no Claude Docs; este arquivo é uma exportação de 19/12/2026. O diagrama de arquitetura não entra na exportação em Markdown.
