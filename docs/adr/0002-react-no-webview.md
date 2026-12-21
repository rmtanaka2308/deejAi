# 0002. Interface em React dentro do WebView

- Estado: Aceita
- Data: 2026-12-19

## Contexto
A interface será escrita por agentes de IA, que rendem mais em React do que em componentes do JUCE.

## Decisão
A interface é uma página React embutida no executável e mostrada no WebView do JUCE (WebView2 no Windows). Ela não usa servidor HTTP e só navega para a própria página. A conversa com o C++ usa o pacote oficial `@juce-framework/webview`.

## Alternativas
- **Interface nativa do JUCE:** menos partes, mas desenvolvimento mais lento com agentes.

## Consequências
O app depende do WebView2 Runtime e explica o que instalar quando ele falta. A tarefa F0-3 mede se uma linha do tempo de 32 faixas fica fluida; se não ficar, esta decisão volta para o dono do projeto.
