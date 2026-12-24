# 0011. shadcn/ui nas telas novas

- Estado: Proposta
- Data: 2026-12-24

## Contexto
A Sala é toda em CSS próprio. As próximas telas (a pergunta ao fechar, o editor de transições e o chat) precisam de diálogos, menus e listas que funcionem pelo teclado e com leitor de tela, o que é difícil de acertar do zero. O dono do projeto aprovou em 24/12/2026 usar o [shadcn/ui](https://github.com/shadcn-ui/ui) oficial (MIT), com as cores e o jeito do app, sem refazer a Sala.

## Decisão
- Os componentes são copiados do shadcn/ui para `ui/components` e simplificados: fica só o que a tela usa. O comportamento (foco, teclado e leitor de tela) vem do Base UI, e o visual, do Tailwind.
- **Base UI, e não Radix:** é o padrão do shadcn/ui desde julho de 2026. Com as regras de segurança da nossa página, o Radix teve um estilo bloqueado e, em um diálogo aberto sem botão próprio, não devolveu o foco ao fechar.
- `ui/components/theme.css` é o único lugar que liga os nomes do shadcn/ui aos nossos [tokens](../design/tokens.css). O tema do Tailwind não entra: cores, espaços, letras, cantos e tempos só vêm dos tokens, e uma classe com outro valor não desenha nada ou é recusada pelo teste. São livres a posição, a ordem na pilha (`z-50`), a altura do conteúdo (`h-fit`) e a largura de texto em `ch`, que a Sala também usa.
- A Sala fica isolada: o reset do Tailwind não entra, um reset pequeno vale só para o que tem `data-slot`, e só as classes escritas em `ui/components` são geradas.

### Como trazer o próximo componente
1. Abra a versão Base UI dele no repositório oficial, em `apps/v4/registry/bases/base/ui`, no commit anotado em [THIRD_PARTY.md](../../THIRD_PARTY.md). Os nomes `cn-…` são do visual deles, em `apps/v4/registry/styles`.
2. Copie para `ui/components` só as partes que a tela usa, com `data-slot` em cada uma. No lugar de `cn` e `cva`, use texto comum. Tire o que for de tema claro, sombra e anel de foco, que já vem do `theme.css`.
3. Troque as medidas pelas que existem. Se faltar um nome, ligue-o a um token no `theme.css`. Token novo é decisão do dono do projeto.
4. Rode `npm test` e abra a cena. `ui/components/theme.test.ts` acusa cor ou medida própria e regra que alcance a Sala. Uma classe que não existe só aparece no autoteste da janela, então ponha lá o componente novo.

### O que não fazer
- Não usar nada do site shadcn.io: é outro projeto, e os termos dele não servem para nós.
- Não instalar a ferramenta `shadcn`, que traz dezenas de pacotes e reescreve arquivos. Ícone ou animação de fora é dependência nova e precisa de aprovação.
- Não usar classes do Tailwind em `ui/room` nem pôr um componente novo dentro de `.room`: o CSS da Sala ganha do Tailwind e mudaria o visual dele.
- Não afrouxar as regras de segurança do `index.html` para um componente funcionar.

## Alternativas
- **Continuar só com CSS próprio:** nenhuma dependência nova, mas cada diálogo ou menu teria de acertar foco, teclado e leitor de tela sozinho.
- **Elemento `<dialog>` do navegador:** resolve este diálogo, mas não os menus e as listas que vêm depois.
- **Tailwind completo, com reset e tema:** o caminho comum, mas mudaria a Sala e traria cores e medidas que não são nossas.

## Consequências
- A página embutida cresce cerca de 22 KB compactados quando a primeira tela usar o diálogo, quase tudo do Base UI. Os próximos componentes dividem essa base.
- A compilação da interface ganha o Tailwind, com programas prontos para cada sistema, e fica cerca de 1 segundo mais lenta.
- Há dois jeitos de escrever estilo: CSS na Sala e classes do Tailwind nas telas novas.
- O código copiado não recebe correções sozinho. As do Base UI chegam ao atualizar o pacote.
