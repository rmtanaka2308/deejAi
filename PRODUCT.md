# deejAi

<!-- impeccable:product-schema 1 -->

## Platform

web

## Users

Pessoas que nunca mixaram e querem ouvir suas músicas no PC. A primeira plataforma é o Windows, com a interface React em uma WebView do JUCE.

## Product Purpose

Na Sala, a pessoa adiciona músicas ou uma pasta e ouve uma mixagem contínua. Pode assumir o controle, mudar a fila e as transições, pedir alterações por texto e desfazê-las.

## Positioning

A pessoa conversa com a IA sobre a mixagem que está ouvindo. A edição manual e os pedidos por texto usam o mesmo projeto e o mesmo histórico de desfazer.

## Operating Context

Durante a reprodução, é preciso reconhecer o que toca agora, o que vem a seguir e qual mudança está em andamento. O chat pode ser recolhido. A Sala é o foco atual. Ao vivo e Estúdio são modos previstos no plano de engenharia.

## Capabilities and Constraints

A interface envia edições pelo barramento de comandos. A reprodução deve continuar durante a análise, os pedidos à IA e as operações em segundo plano. O modo automático pode reorganizar a fila. Um mashup pronto mantém as músicas juntas até a pessoa desfazer a ligação.

## Brand Commitments

Preservar o nome deejAi e o português do Brasil. Explicar termos de DJ em linguagem de iniciante.

## Evidence on Hand

[Engenharia](docs/engenharia.md) é a fonte da verdade. As [decisões de interface](docs/design/README.md) distinguem as propostas dos desenhos aprovados. A [galeria](ui/scenes.html) usa componentes reais com dados simulados e sem áudio.

## Product Principles

- Manter a música tocando enquanto a pessoa edita.
- Mostrar o efeito das mudanças e permitir desfazê-las.
- Dar acesso ao controle manual mesmo a quem começou pela automação.
- Deixar a música e a fila em primeiro plano.

## Accessibility & Inclusion

Preservar contraste AA, operação por teclado e foco visível. Respeitar a preferência por movimento reduzido.
