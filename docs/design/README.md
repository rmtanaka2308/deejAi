# Design

Em 30/12/2026, o dono do projeto aprovou a atualização visual da Sala, do chat, das configurações e da [janela de Letras](componentes.md#janela-de-letras). O tema escuro do [T3 Code](https://github.com/pingdotgg/t3code/blob/554d7cfc11964e1e21c1a0969101e737d162bb45/apps/web/src/index.css) serviu de referência. O deejAi mantém as cores por música, com superfícies neutras e destaque em pêssego. Os protótipos anteriores registram as decisões de fluxo.

O [protótipo das contas da IA](contas.html) e a [especificação da troca de conta](contas.md), da #574, foram aprovados pelo dono do projeto em 29/12/2026.

O dono do projeto escolheu em 19/12/2026 a proposta C, "etapas": uma barra guia a pessoa por importar, arranjar, mixar e exportar, a linha do tempo ocupa a largura toda e a conversa com a IA fica no rodapé.

**Motivo da escolha:** um painel da IA na lateral tomaria espaço útil de mexer na música. Por isso, nenhum painel fixo ocupa as laterais da linha do tempo, e o que fica no rodapé pode ser recolhido.

- [Protótipo da tela principal](tela-principal.html): sem áudio e sem IA. Serve de referência visual, não de código para copiar.
- [Tokens visuais](tokens.css)
- [Componentes, interações e contraste AA](componentes.md)

O dono do projeto aprovou o visual em 19/12/2026.

Em 20/12/2026 o app passou a ter três modos ([engenharia.md](../engenharia.md)). A tela acima, com a barra de etapas e a linha do tempo, vale para o **Estúdio**, da fase 3A em diante. As fases citadas na proposta C são as antigas. Os tokens e os componentes básicos valem para os três modos.

O [protótipo da Sala com chat](sala.html) (F1-21) foi aprovado pelo dono do projeto em 20/12/2026. Use o seletor no topo para conferir os estados da fase 1.

Em 27/12/2026, o dono do projeto escolheu **Ondas** para o [mashup na Sala](mashup.html). A [especificação da fase 3B](mashup.md) reúne as decisões, os textos e os estados da separação, da troca por stems e das citações no chat.

O [protótipo das configurações, do guia para instalar a IA, do seletor de modelo e do chat ao lado da Sala](configuracoes.html) tem a [especificação](configuracoes.md) com as decisões de 27/12/2026 e o que ainda espera aprovação.

Os componentes de verdade da Sala ficam em `ui/room`. Para abrir cada cena no navegador, sem o app, rode `npm run scenes` dentro de `ui`.

As telas novas usam os componentes de `ui/components`, feitos a partir do shadcn/ui com os mesmos tokens ([ADR 0011](../adr/0011-shadcn-ui-nas-telas-novas.md)). O primeiro é a pergunta antes de fechar: escolha a cena “Pergunta antes de fechar”.

O [editor de transição por partes](transicao.html) e a [especificação do RF-42](transicao.md) foram aprovados pelo dono do projeto em 29/12/2026.
