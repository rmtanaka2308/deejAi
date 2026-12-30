# deejAi

App de DJ com IA para iniciantes, em três modos que usam o mesmo projeto:

- **Sala:** você coloca as suas músicas e o app mixa sozinho. Com amigos conectados, o grupo vota.
- **Ao vivo:** você mixa na hora em dois decks, com ajuda do app.
- **Estúdio:** você monta sets, corta e faz mashup.

Nos três, você também pode pedir em texto, e a IA muda a mixagem.

O projeto está em construção. A Sala já toca as suas músicas uma depois da outra, sem silêncio, com uma troca de 3 segundos. A troca no ritmo, o chat e os convidados vêm depois. Os outros dois modos ainda não existem. O [documento de engenharia](docs/engenharia.md) tem o plano.

## Base técnica

- Motor de áudio em C++ com JUCE e Tracktion Engine
- Interface em React dentro do WebView do JUCE
- Windows primeiro, depois Linux e macOS
- IA pela assinatura do Claude Code ou Codex, ou pelos modelos gratuitos do OpenRouter, com as ferramentas do estúdio via MCP

O modelo e o barramento ficam em `core/`. O contrato de comandos fica em `contract/` e o armazenamento em `storage/`. A Sala fica em `room/`: lê os arquivos, monta a mixagem pelo barramento e acompanha a reprodução. Esses módulos e seus testes compilam e ligam sem o Tracktion. No app, só `audio/` usa o Tracktion diretamente. As provas em `probes/` também têm acesso a ele.

## Usar os modelos gratuitos do OpenRouter

Crie uma [chave pessoal no OpenRouter](https://openrouter.ai/settings/keys). Feche o deejAi e, no PowerShell do Windows, execute o comando abaixo. Cole a chave só quando o terminal pedir e aperte Enter. Assim ela fica fora do histórico de comandos.

```powershell
$env:OPENROUTER_API_KEY = [System.Net.NetworkCredential]::new("", (Read-Host -AsSecureString)).Password
```

No Linux, use `read -rs OPENROUTER_API_KEY && export OPENROUTER_API_KEY` no Bash. Abra o executável pelo mesmo terminal. A configuração vale para essa sessão. Nunca cole a chave no chat nem a salve no projeto.

Escolha **OpenRouter** no chat. O padrão `openrouter/free` seleciona um modelo gratuito com as ferramentas necessárias. Você pode escolher uma variante gratuita específica na lista. Se ela estiver indisponível, a ponte tenta a seleção gratuita automática. A disponibilidade e os limites variam. A conversa e os resultados de texto das ferramentas vão ao serviço e aos provedores do modelo. O áudio fica no computador.

## Compilar, testar e abrir no Windows

Use o Windows 11 x64 com Visual Studio 2022 Build Tools, a carga de trabalho **Desenvolvimento para desktop com C++** (MSVC v143 e Windows SDK) e o Microsoft Edge WebView2 Runtime Evergreen. O CMake baixa o SDK do WebView2, JUCE, Tracktion Engine e o Node.js que vai dentro do app, e o vcpkg compila o Catch2 e as bibliotecas de áudio. Tenha Git, CMake 3.25 ou mais recente, Ninja e Node.js 22.12 ou mais recente com npm no PATH. A primeira compilação precisa de internet. Prefira um caminho curto para o clone.

Na raiz do clone, execute no PowerShell:

```powershell
.\build.cmd debug abrir
```

O script localiza o MSVC com vswhere, configura o Ninja, instala as dependências da interface com `npm ci`, compila a página React e a incorpora ao executável. O CTest roda os testes dos módulos, verifica o isolamento do Tracktion e executa os testes Vitest e um autoteste que abre uma janela WebView2 real. O autoteste é um programa à parte, `deejAi-self-test`, feito do mesmo código do app com uma página de teste. Ele confirma a versão e o evento recebidos pela página, fecha a janela e devolve erro se a comunicação ultrapassar 30 segundos. Execute em uma sessão gráfica.

Com `abrir`, o script abre outra janela para uso após os testes. Para apenas compilar e testar, use `.\build.cmd debug` ou `.\build.cmd release`. Para abrir depois, execute `out\wd\app\deejai_app_artefacts\Debug\deejAi.exe` ou `out\wr\app\deejai_app_artefacts\Release\deejAi.exe`. Os arquivos da página vêm do próprio aplicativo. O WebView2 mantém seu perfil em `%LOCALAPPDATA%\deejAi\WebView2`, e o autoteste usa uma pasta temporária própria.

## Presets para Linux

Os presets `linux-debug` e `linux-release` usam Clang e Ninja. Além de CMake, Node.js e npm, o JUCE precisa de pkg-config e dos cabeçalhos de desenvolvimento de X11, FreeType, Fontconfig, GTK 3 e WebKitGTK 4.1 (ou 4.0). Em uma sessão gráfica com essas ferramentas, use:

```sh
cmake --preset linux-debug
cmake --build --preset linux-debug
ctest --preset linux-debug
```

## Integração contínua e formatação

O trabalho entra pela branch `develop`. A `main` só recebe o que já passou por ela e foi aprovado pelo dono do projeto. Nos pull requests, a CI do GitHub Actions roda as checagens rápidas (`format`: formatação C++ com `clang-format-18` e [.clang-format](.clang-format), tipos gerados, testes dos scripts e da ponte, e tipos TypeScript com `tsc --noEmit`). A compilação e os testes completos no Windows (`debug` e `release`, com `build.cmd`) e no Linux (`debug`, com Clang e `xvfb-run`) rodam na `develop` a cada integração com código, sob demanda (`workflow_dispatch`), ou em pull requests com a etiqueta `com-build` — exceto, na `develop` e com a etiqueta, quando a mudança só altera documentos (arquivos `.md`, ou `.html` e `.json` em `docs/`). O job final `ci` só passa quando todos os jobs esperados passam.

Para conferir e formatar o código C++ localmente:

```powershell
git ls-files '*.h' '*.cpp' | ForEach-Object { clang-format --dry-run --Werror --style=file $_ }
git ls-files '*.h' '*.cpp' | ForEach-Object { clang-format -i --style=file $_ }
```

Para conferir os tipos TypeScript:

```powershell
npm --prefix ui ci --no-audit --no-fund
npm --prefix ui exec tsc -- --noEmit -p ui
```

## Documentação

- [Documento de engenharia](docs/engenharia.md): requisitos, arquitetura, fases e decisões em aberto. É a versão oficial.
- [Plano das fases 0 e 1](docs/plano-fases-0-e-1.md): escolhas técnicas e tarefas, aprovado.
- [Comparativo com projetos similares](docs/comparativo.md)
- [Regras para agentes](AGENTS.md): papéis, fluxo de trabalho e padrões de código.
- [Decisões de arquitetura](docs/adr/README.md)
- [Dependências de terceiros](THIRD_PARTY.md)

## Licença

[GNU AGPLv3](LICENSE).
