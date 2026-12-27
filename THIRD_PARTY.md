# Dependências de terceiros

O deejAi usa a opção AGPLv3 do JUCE e do pacote oficial da ponte. O CMake confere o SHA-256 de cada arquivo que baixa; o vcpkg confere o SHA-512 dos seus. O SDK fornece cabeçalhos e o carregador estático do WebView2. O runtime Evergreen é fornecido pelo sistema do usuário.

| Dependência | Versão | Licença | Origem |
| --- | --- | --- | --- |
| JUCE | 9.0.7, commit `ae9ad0d7bc5f7a96d11c69b23c1560132aadb99a` | AGPLv3 | [Licença do JUCE](https://github.com/juce-framework/JUCE/blob/9.0.7/LICENSE.md) |
| Catch2 (só nos testes) | `3.8.1`, port local do vcpkg, SHA-256 `11e422a9d5a0a1732b3845ebb374c2d17e9d04337f3e717b21210be4ec2ec45b` | BSL-1.0 | [Licença do Catch2](https://github.com/catchorg/Catch2/blob/v3.8.1/LICENSE.txt), instalada pelo [port](cmake/ports/catch2/portfile.cmake) |
| Tracktion Engine | commit `7fc40718905c2e98804584831725cb39810681e5` (`VERSION.md`: `3.5.0`; `Engine::getVersion()`: `Tracktion Engine v3.1.0`), SHA-256 `428ea858b248d2c696e245b691099eb860c7815836dab439d0c75249243df252` | GPL-3.0-or-later (opção livre da licença dupla GPL3+/comercial) | [Licença do Tracktion Engine](https://github.com/Tracktion/tracktion_engine/blob/7fc40718905c2e98804584831725cb39810681e5/LICENSE.md) |
| ONNX Runtime CPU x64 | `1.32.0`, port local do vcpkg, SHA-256 Windows `aaa1d04fcf86bd31e84b90bc0cbde80e632bd0720dcc5d8ba05c4fe45c09d127`, Linux `bb169b7e374731730d2ae406fb39de7be4b315f413a9132efe896261c31bb503` | MIT | [Binários oficiais](https://github.com/microsoft/onnxruntime/releases/tag/v1.32.0), [licença](https://github.com/microsoft/onnxruntime/blob/v1.32.0/LICENSE) e avisos de terceiros instalados pelo [port](cmake/ports/onnxruntime/portfile.cmake) |
| Beat This! (pesos, JKU Linz) | `1.1.0`, checkpoint `final0` convertido para ONNX opset 17, SHA-256 `604b292a3404c169f6430bdaa182dc42f68bb80a3a5992c8ea6f7047f5bff5af` | MIT | [Modelo](https://github.com/rmtanaka2308/deejAi/releases/download/modelo-beat-this-final0-v1/beat_this_final0.onnx), [licença](https://github.com/rmtanaka2308/deejAi/releases/download/modelo-beat-this-final0-v1/LICENSE-beat-this.txt) |
| Demucs (Meta Platforms), no programa `deejai_separator`, que vai na pasta do app: o grafo do htdemucs, sem nenhum peso, e as contas portadas para C++ do espectro (`separator/SegmentSpectrum.cpp`) e da divisão em trechos (`separator/Separation.cpp`) | grafo exportado e contas portadas do pacote `demucs` `4.0.1`, SHA-256 do grafo `8554af51111c7588c73f9bf209c3098df47bf36b1a2ab01dc80fb7669c292017` | MIT, em `separator/LICENSE-demucs.txt` na pasta do app | [Código](https://github.com/facebookresearch/demucs), [licença](separator/model/LICENSE-demucs.txt), [como o grafo foi gerado](separator/model/README.md). Os pesos oficiais são só para uso pessoal e de pesquisa: não estão no repositório nem no instalador. Cada pessoa os baixa do endereço oficial, depois de aceitar o aviso |
| FFmpeg | `9.1` (port vcpkg `9.1#3`, tag `n9.1`, SHA-512 `07f011a15b40b3620dddd438be595952858c10868c799a50fda2adc14dbf605a47fe2819db387d9bf6fbf960b7182b6f1648bd933b5bf62f6f6db7153a0fe822`) | LGPL-2.1-or-later (`COPYING.LGPLv2.1`, sem `nonfree` e sem `gpl`) | [Licença do FFmpeg](https://github.com/FFmpeg/FFmpeg/blob/n9.1/LICENSE.md) |
| vcpkg | commit `9818f30a97c7d9a6e00fc86708cd065773d16ec8` (ferramenta `vcpkg` `2026-11-30-43a535d19973ad34883828ded8ccac274e6905ed`; apenas tempo de build) | MIT | [Licença do vcpkg](https://github.com/microsoft/vcpkg/blob/9818f30a97c7d9a6e00fc86708cd065773d16ec8/LICENSE.txt) |
| Node.js (vai na pasta do app, para a ponte de agentes e para baixar o modelo da separação) | `26.15.1`, SHA-256 Windows `d2547f11d5f9b9d227c73ae32ce7c47ea9acfdf1fe77421268909c5e0c37de1e`, Linux `382e7f8a496c242fcfa2063d23d7904cb5b0629a6cb059e26548f047511e41ae` | MIT. As partes que ele inclui, como V8, OpenSSL, libuv e ICU, têm licenças próprias, todas no mesmo arquivo `LICENSE`, que vai em `node/` na pasta do app | [Binários oficiais](https://nodejs.org/dist/v26.15.1/), [licença](https://github.com/nodejs/node/blob/v26.15.1/LICENSE) |
| SDK Microsoft.Web.WebView2 | 1.0.4402.50 | BSD-3-Clause | [Licença do pacote NuGet](https://www.nuget.org/packages/Microsoft.Web.WebView2/1.0.4402.50/License) |
| @base-ui/react | 1.10.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/@base-ui/react/v/1.10.0) |
| @juce-framework/webview | 1.0.0 | AGPL-3.0-only (opção adotada) | [Pacote publicado](https://www.npmjs.com/package/@juce-framework/webview/v/1.0.0) |
| @tailwindcss/vite | 4.3.5 | MIT | [Pacote publicado](https://www.npmjs.com/package/@tailwindcss/vite/v/4.3.5) |
| @types/react | 19.2.2 | MIT | [Pacote publicado](https://www.npmjs.com/package/@types/react/v/19.2.2) |
| @types/react-dom | 19.2.2 | MIT | [Pacote publicado](https://www.npmjs.com/package/@types/react-dom/v/19.2.2) |
| @vitejs/plugin-react | 5.1.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@vitejs/plugin-react/v/5.1.1) |
| lucide-react | 1.96.0 | ISC. Os ícones que vieram do Feather, como a lixeira, são MIT (os dois textos estão no `LICENSE` do pacote) | [Pacote publicado](https://www.npmjs.com/package/lucide-react/v/1.96.0) |
| react | 19.2.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/react/v/19.2.7) |
| react-dom | 19.2.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/react-dom/v/19.2.7) |
| react-markdown (formatação das respostas da IA) | 10.1.0 | MIT. As dependências dele, fixadas em `ui/package-lock.json`, também são MIT, menos `@ungap/structured-clone`, que é ISC | [Pacote publicado](https://www.npmjs.com/package/react-markdown/v/10.1.0) |
| remark-gfm (tabelas nas respostas da IA) | 4.0.1 | MIT, como todas as dependências dele | [Pacote publicado](https://www.npmjs.com/package/remark-gfm/v/4.0.1) |
| shadcn/ui (código copiado em `ui/components`) | commit `b37b8de86abf8da35698ac8a0249118959330ed6` | MIT | [Repositório oficial](https://github.com/shadcn-ui/ui/tree/b37b8de86abf8da35698ac8a0249118959330ed6), [licença](ui/components/LICENSE) |
| tailwindcss | 4.3.5 | MIT | [Pacote publicado](https://www.npmjs.com/package/tailwindcss/v/4.3.5) |
| typescript | 5.9.3 | Apache-2.0 | [Pacote publicado](https://www.npmjs.com/package/typescript/v/5.9.3) |
| vite | 7.3.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/vite/v/7.3.1) |
| vitest | 4.1.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/vitest/v/4.1.0) |

## Bibliotecas embutidas no Tracktion Engine

Compiladas junto com o alvo `deejai_tracktion` a partir do código-fonte do Tracktion Engine no commit fixado acima. O Signalsmith Stretch e o signalsmith-linear também são compilados no alvo `deejai_media`, a partir dos mesmos cabeçalhos. Licenças conferidas nos arquivos de licença e cabeçalhos do código.

| Biblioteca | Caminho em `modules/` | Versão declarada | Licença |
| --- | --- | --- | --- |
| CHOC | `3rd_party/choc` | não declarada | ISC (`LICENSE.md`) |
| crill | `3rd_party/crill` | não declarada | BSL-1.0 (`LICENSE.txt`) |
| tl::expected | `3rd_party/expected` | 1.1.0 | CC0-1.0 (`expected.hpp`) |
| libsamplerate | `3rd_party/libsamplerate` | não declarada | BSD-2-Clause (`common.h`, `samplerate.c`) |
| magic_enum | `3rd_party/magic_enum` | 0.9.3 | MIT (`magic_enum.hpp`) |
| rigtorp/MPMCQueue | `3rd_party/rigtorp` | não declarada | MIT (`MPMCQueue.h`) |
| rpmalloc | `3rd_party/rpmalloc` | não declarada | Domínio público (`rpmalloc.h`) |
| farbot | `tracktion_graph/3rd_party/farbot` | não declarada | MIT (`LICENSE`) |
| moodycamel::ConcurrentQueue | `tracktion_graph/3rd_party/concurrentqueue.h` | não declarada | BSD-2-Clause ou BSL-1.0 (cabeçalho do arquivo) |
| LightweightSemaphore | `tracktion_graph/3rd_party/lightweightsemaphore.h` | não declarada | zlib, na parte derivada de Jeff Preshing; adaptação de Cameron Desrochers, autor do ConcurrentQueue (cabeçalho do arquivo) |
| zlib (modificada, dentro do CHOC) | `3rd_party/choc/choc/containers/choc_zlib.h` | 1.2.3 | Zlib (texto no próprio arquivo) |
| SoundTouch | `tracktion_engine/3rd_party/soundtouch` | 2.1pre | LGPL-2.1-or-later (`FIFOSampleBuffer.h`; `BPMDetect`/`PeakFinder`/`FIFOSampleBuffer` sempre compilados, restante com `TRACKTION_ENABLE_TIMESTRETCH_SOUNDTOUCH=1`) |
| signalsmith-stretch | `tracktion_engine/3rd_party/signalsmith-stretch` | 1.3.2 (`signalsmith-stretch.h`) | MIT (`LICENSE.txt`; compilada com `TRACKTION_ENABLE_TIMESTRETCH_SIGNALSMITH=1`) |
| signalsmith-linear | `tracktion_engine/3rd_party/signalsmith-stretch/signalsmith-linear` | não declarada | MIT (`LICENSE.txt`; dependência interna de `signalsmith-stretch`) |

Outras bibliotecas presentes na árvore do Tracktion não são compiladas com as flags atuais: `doctest` (MIT, só com `TRACKTION_UNIT_TESTS=1`) e `airwindows` (MIT conforme `tracktion_engine.h`, só com `TRACKTION_AIR_WINDOWS=1`).

## Tom via vcpkg

| Biblioteca | Versão e SHA-256 do arquivo de origem | Licença |
| --- | --- | --- |
| [libkeyfinder](https://github.com/mixxxdj/libkeyfinder/archive/2.2.8.tar.gz) | `2.2.8` (commit `b33b5a88e04a5182dd19c38c57762925631118fd`), `a54fc6c5ff435bb4b447f175bc97f9081fb5abf0edd5d125e6f5215c8fff4d11` | GPL-3.0-or-later (`LICENSE` e cabeçalhos) |
| [FFTW](https://www.fftw.org/fftw-3.3.10.tar.gz) | `3.3.10`, `56c932549852cddcfafdab3820b0200c7742675be92179e59e6215b340e26467` | GPL-2.0-or-later (`COPYRIGHT` e `COPYING`) |

O alvo `deejai_media` liga a libkeyfinder e sua dependência FFTW de precisão dupla estaticamente em `x64-windows-static-md` e `x64-linux`. Nenhuma DLL nova vai para o instalador. A curva de energia não usa biblioteca externa.

O separador de stems (`separator/`) usa a mesma FFTW, também ligada estaticamente.

O [port da libkeyfinder](https://github.com/microsoft/vcpkg/tree/9818f30a97c7d9a6e00fc86708cd065773d16ec8/ports/libkeyfinder) e o [port local da FFTW](cmake/ports/fftw3/portfile.cmake) verificam os arquivos por SHA-512. O CMake original da FFTW 3.3.10 ainda declara 3.3.9 nos metadados gerados. O port compila o arquivo oficial sem alterações.

Além das ferramentas já usadas pelo FFmpeg, o build usa `vcpkg-cmake-config` de `2026-07-21` (MIT, árvore Git `51befcb03097f8d19c1c59f9ec3625e69d85322a` no vcpkg fixado). Essa ferramenta não entra no binário.

## FFmpeg via vcpkg (modo manifesto)

Compilado pelo vcpkg em modo manifesto ([vcpkg.json](vcpkg.json), baseline `9818f30a97c7d9a6e00fc86708cd065773d16ec8`, triplet `x64-windows-static-md` no Windows e `x64-linux` no Linux) e ligado de forma `PRIVATE` ao alvo `deejai_media`.

- **Versão e bibliotecas ligadas no binário:** FFmpeg `9.1` (`libavutil` `61.19.100`, `libavcodec` `63.24.100`, `libavformat` `63.16.100`, `libswresample` `7.6.100`).
- **Licença confirmada pelo `configure`:** `LGPL version 2.1 or later` (`COPYING.LGPLv2.1`), compatível com a AGPLv3 do projeto.
- **Recursos do port habilitados (`default-features: false`):** apenas `avcodec`, `avformat` e `swresample` (mais `libavutil`, sempre incluída).
- **Opções exatas de compilação do `configure`:**
  - Comuns: `--enable-pic --disable-doc --enable-runtime-cpudetect --disable-autodetect --enable-avcodec --enable-avformat --enable-swresample --disable-avdevice --disable-avfilter --disable-swscale --disable-ffmpeg --disable-ffplay --disable-ffprobe --disable-network --disable-openssl --disable-schannel --disable-securetransport` e todas as bibliotecas externas desabilitadas (`--disable-libmp3lame`, `--disable-libopus`, `--disable-libvorbis`, `--disable-libx264`, `--disable-libx265`, `--disable-libfdk-aac`, `--disable-libaom`, `--disable-libdav1d`, `--disable-libvpx`, `--disable-libwebp`, `--disable-zlib`, `--disable-bzlib`, `--disable-lzma`, `--disable-iconv` etc.); sem `--enable-nonfree`, sem `--enable-gpl` e sem `--enable-version3`.
  - Windows (`x64-windows-static-md`): `--toolchain=msvc --target-os=win32 --enable-w32threads --enable-d3d11va --enable-d3d12va --enable-dxva2 --enable-mediafoundation --extra-cflags=-DHAVE_UNISTD_H=0` (estático, CRT `-MD`/`-MDd`).
  - Linux (`x64-linux`): `--target-os=linux --enable-pthreads` (estático).
- **Dependências trazidas para o binário final:** nenhuma biblioteca externa de terceiros além das quatro bibliotecas do próprio FFmpeg acima. Apenas bibliotecas padrão do sistema operacional entram na ligação (`mfuuid`, `strmiids`, `ole32`, `user32`, `bcrypt` no Windows; `m` e `pthread` no Linux).
- **Ferramentas de host usadas apenas no tempo de build pelo vcpkg (não entram no binário):** `ffmpeg-bin2c` `9.1` (LGPL-2.1-or-later), `pkgconf` `3.0.11` (ISC), `vcpkg-cmake` `2026-11-09` (MIT), `vcpkg-cmake-get-vars` `2026-12-07` (MIT), `vcpkg-pkgconfig-get-modules` `2024-04-03` (MIT), `vcpkg-tool-meson` `1.12.1#2` (Apache-2.0), `nasm` (BSD-2-Clause) e MSYS2/automake no Windows.

## Dependências transitivas da interface

O npm verifica a integridade dos pacotes pelo [arquivo de bloqueio](ui/package-lock.json). A relação inclui pacotes opcionais para outras plataformas. Cada pacote publicado contém seus avisos de licença.

- **Vão dentro do app:** `@juce-framework/webview`, `react`, `react-dom` e, com eles, `scheduler`. Da `lucide-react`, só os ícones usados. Com o diálogo das telas novas, também `@base-ui/react`, `@base-ui/utils`, `@floating-ui/utils` e `use-sync-external-store`. Do Tailwind vai só o CSS que ele gera.
- **Podem ir com os próximos componentes:** `@babel/runtime`, `@floating-ui/core`, `@floating-ui/dom`, `@floating-ui/react-dom` e `reselect`, que o Base UI traz e o diálogo não usa.
- **Só compilam ou testam a interface:** todos os outros. Entre eles, o `lightningcss` é MPL-2.0 e não vai no app.

| Pacote | Versão | Licença declarada pelo pacote | Origem |
| --- | --- | --- | --- |
| @babel/code-frame | 7.29.20 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/code-frame/v/7.29.20) |
| @babel/compat-data | 7.29.17 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/compat-data/v/7.29.17) |
| @babel/core | 7.29.21 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/core/v/7.29.21) |
| @babel/generator | 7.29.21 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/generator/v/7.29.21) |
| @babel/helper-compilation-targets | 7.29.17 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/helper-compilation-targets/v/7.29.17) |
| @babel/helper-globals | 7.29.17 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/helper-globals/v/7.29.17) |
| @babel/helper-module-imports | 7.29.17 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/helper-module-imports/v/7.29.17) |
| @babel/helper-module-transforms | 7.29.20 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/helper-module-transforms/v/7.29.20) |
| @babel/helper-plugin-utils | 7.29.17 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/helper-plugin-utils/v/7.29.17) |
| @babel/helper-string-parser | 7.29.20 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/helper-string-parser/v/7.29.20) |
| @babel/helper-validator-identifier | 7.29.20 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/helper-validator-identifier/v/7.29.20) |
| @babel/helper-validator-option | 7.29.17 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/helper-validator-option/v/7.29.17) |
| @babel/helpers | 7.29.20 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/helpers/v/7.29.20) |
| @babel/parser | 7.29.21 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/parser/v/7.29.21) |
| @babel/plugin-transform-react-jsx-self | 7.29.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/plugin-transform-react-jsx-self/v/7.29.7) |
| @babel/plugin-transform-react-jsx-source | 7.29.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/plugin-transform-react-jsx-source/v/7.29.7) |
| @babel/runtime | 8.1.8 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/runtime/v/8.1.8) |
| @babel/template | 7.29.17 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/template/v/7.29.17) |
| @babel/traverse | 7.29.20 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/traverse/v/7.29.20) |
| @babel/types | 7.29.20 | MIT | [Pacote publicado](https://www.npmjs.com/package/@babel/types/v/7.29.20) |
| @base-ui/utils | 0.6.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/@base-ui/utils/v/0.6.0) |
| @emnapi/core | 1.11.3 | MIT | [Pacote publicado](https://www.npmjs.com/package/@emnapi/core/v/1.11.3) |
| @emnapi/runtime | 1.11.3 | MIT | [Pacote publicado](https://www.npmjs.com/package/@emnapi/runtime/v/1.11.3) |
| @emnapi/wasi-threads | 1.2.3 | MIT | [Pacote publicado](https://www.npmjs.com/package/@emnapi/wasi-threads/v/1.2.3) |
| @esbuild/aix-ppc64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/aix-ppc64/v/0.27.7) |
| @esbuild/android-arm | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/android-arm/v/0.27.7) |
| @esbuild/android-arm64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/android-arm64/v/0.27.7) |
| @esbuild/android-x64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/android-x64/v/0.27.7) |
| @esbuild/darwin-arm64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/darwin-arm64/v/0.27.7) |
| @esbuild/darwin-x64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/darwin-x64/v/0.27.7) |
| @esbuild/freebsd-arm64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/freebsd-arm64/v/0.27.7) |
| @esbuild/freebsd-x64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/freebsd-x64/v/0.27.7) |
| @esbuild/linux-arm | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/linux-arm/v/0.27.7) |
| @esbuild/linux-arm64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/linux-arm64/v/0.27.7) |
| @esbuild/linux-ia32 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/linux-ia32/v/0.27.7) |
| @esbuild/linux-loong64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/linux-loong64/v/0.27.7) |
| @esbuild/linux-mips64el | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/linux-mips64el/v/0.27.7) |
| @esbuild/linux-ppc64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/linux-ppc64/v/0.27.7) |
| @esbuild/linux-riscv64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/linux-riscv64/v/0.27.7) |
| @esbuild/linux-s390x | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/linux-s390x/v/0.27.7) |
| @esbuild/linux-x64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/linux-x64/v/0.27.7) |
| @esbuild/netbsd-arm64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/netbsd-arm64/v/0.27.7) |
| @esbuild/netbsd-x64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/netbsd-x64/v/0.27.7) |
| @esbuild/openbsd-arm64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/openbsd-arm64/v/0.27.7) |
| @esbuild/openbsd-x64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/openbsd-x64/v/0.27.7) |
| @esbuild/openharmony-arm64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/openharmony-arm64/v/0.27.7) |
| @esbuild/sunos-x64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/sunos-x64/v/0.27.7) |
| @esbuild/win32-arm64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/win32-arm64/v/0.27.7) |
| @esbuild/win32-ia32 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/win32-ia32/v/0.27.7) |
| @esbuild/win32-x64 | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/@esbuild/win32-x64/v/0.27.7) |
| @floating-ui/core | 1.8.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@floating-ui/core/v/1.8.1) |
| @floating-ui/dom | 1.8.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@floating-ui/dom/v/1.8.1) |
| @floating-ui/react-dom | 2.1.10 | MIT | [Pacote publicado](https://www.npmjs.com/package/@floating-ui/react-dom/v/2.1.10) |
| @floating-ui/utils | 0.2.13 | MIT | [Pacote publicado](https://www.npmjs.com/package/@floating-ui/utils/v/0.2.13) |
| @jridgewell/gen-mapping | 0.3.13 | MIT | [Pacote publicado](https://www.npmjs.com/package/@jridgewell/gen-mapping/v/0.3.13) |
| @jridgewell/remapping | 2.3.5 | MIT | [Pacote publicado](https://www.npmjs.com/package/@jridgewell/remapping/v/2.3.5) |
| @jridgewell/resolve-uri | 3.1.3 | MIT | [Pacote publicado](https://www.npmjs.com/package/@jridgewell/resolve-uri/v/3.1.3) |
| @jridgewell/sourcemap-codec | 1.6.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/@jridgewell/sourcemap-codec/v/1.6.0) |
| @jridgewell/trace-mapping | 0.3.31 | MIT | [Pacote publicado](https://www.npmjs.com/package/@jridgewell/trace-mapping/v/0.3.31) |
| @napi-rs/wasm-runtime | 1.2.2 | MIT | [Pacote publicado](https://www.npmjs.com/package/@napi-rs/wasm-runtime/v/1.2.2) |
| @rolldown/pluginutils | 1.0.0-beta.47 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rolldown/pluginutils/v/1.0.0-beta.47) |
| @rollup/rollup-android-arm-eabi | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-android-arm-eabi/v/4.71.1) |
| @rollup/rollup-android-arm64 | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-android-arm64/v/4.71.1) |
| @rollup/rollup-android-x64 | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-android-x64/v/4.71.1) |
| @rollup/rollup-darwin-arm64 | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-darwin-arm64/v/4.71.1) |
| @rollup/rollup-darwin-x64 | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-darwin-x64/v/4.71.1) |
| @rollup/rollup-freebsd-arm64 | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-freebsd-arm64/v/4.71.1) |
| @rollup/rollup-freebsd-x64 | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-freebsd-x64/v/4.71.1) |
| @rollup/rollup-linux-arm-gnueabihf | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-linux-arm-gnueabihf/v/4.71.1) |
| @rollup/rollup-linux-arm-musleabihf | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-linux-arm-musleabihf/v/4.71.1) |
| @rollup/rollup-linux-arm64-gnu | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-linux-arm64-gnu/v/4.71.1) |
| @rollup/rollup-linux-arm64-musl | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-linux-arm64-musl/v/4.71.1) |
| @rollup/rollup-linux-loong64-gnu | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-linux-loong64-gnu/v/4.71.1) |
| @rollup/rollup-linux-loong64-musl | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-linux-loong64-musl/v/4.71.1) |
| @rollup/rollup-linux-ppc64-gnu | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-linux-ppc64-gnu/v/4.71.1) |
| @rollup/rollup-linux-ppc64-musl | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-linux-ppc64-musl/v/4.71.1) |
| @rollup/rollup-linux-riscv64-gnu | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-linux-riscv64-gnu/v/4.71.1) |
| @rollup/rollup-linux-riscv64-musl | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-linux-riscv64-musl/v/4.71.1) |
| @rollup/rollup-linux-s390x-gnu | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-linux-s390x-gnu/v/4.71.1) |
| @rollup/rollup-linux-x64-gnu | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-linux-x64-gnu/v/4.71.1) |
| @rollup/rollup-linux-x64-musl | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-linux-x64-musl/v/4.71.1) |
| @rollup/rollup-openbsd-x64 | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-openbsd-x64/v/4.71.1) |
| @rollup/rollup-openharmony-arm64 | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-openharmony-arm64/v/4.71.1) |
| @rollup/rollup-win32-arm64-msvc | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-win32-arm64-msvc/v/4.71.1) |
| @rollup/rollup-win32-ia32-msvc | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-win32-ia32-msvc/v/4.71.1) |
| @rollup/rollup-win32-x64-gnu | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-win32-x64-gnu/v/4.71.1) |
| @rollup/rollup-win32-x64-msvc | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@rollup/rollup-win32-x64-msvc/v/4.71.1) |
| @standard-schema/spec | 1.1.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/@standard-schema/spec/v/1.1.0) |
| @tailwindcss/node | 4.3.5 | MIT | [Pacote publicado](https://www.npmjs.com/package/@tailwindcss/node/v/4.3.5) |
| @tailwindcss/oxide | 4.3.5 | MIT | [Pacote publicado](https://www.npmjs.com/package/@tailwindcss/oxide/v/4.3.5) |
| @tailwindcss/oxide-android-arm64 | 4.3.5 | MIT | [Pacote publicado](https://www.npmjs.com/package/@tailwindcss/oxide-android-arm64/v/4.3.5) |
| @tailwindcss/oxide-darwin-arm64 | 4.3.5 | MIT | [Pacote publicado](https://www.npmjs.com/package/@tailwindcss/oxide-darwin-arm64/v/4.3.5) |
| @tailwindcss/oxide-darwin-x64 | 4.3.5 | MIT | [Pacote publicado](https://www.npmjs.com/package/@tailwindcss/oxide-darwin-x64/v/4.3.5) |
| @tailwindcss/oxide-freebsd-x64 | 4.3.5 | MIT | [Pacote publicado](https://www.npmjs.com/package/@tailwindcss/oxide-freebsd-x64/v/4.3.5) |
| @tailwindcss/oxide-linux-arm-gnueabihf | 4.3.5 | MIT | [Pacote publicado](https://www.npmjs.com/package/@tailwindcss/oxide-linux-arm-gnueabihf/v/4.3.5) |
| @tailwindcss/oxide-linux-arm64-gnu | 4.3.5 | MIT | [Pacote publicado](https://www.npmjs.com/package/@tailwindcss/oxide-linux-arm64-gnu/v/4.3.5) |
| @tailwindcss/oxide-linux-arm64-musl | 4.3.5 | MIT | [Pacote publicado](https://www.npmjs.com/package/@tailwindcss/oxide-linux-arm64-musl/v/4.3.5) |
| @tailwindcss/oxide-linux-x64-gnu | 4.3.5 | MIT | [Pacote publicado](https://www.npmjs.com/package/@tailwindcss/oxide-linux-x64-gnu/v/4.3.5) |
| @tailwindcss/oxide-linux-x64-musl | 4.3.5 | MIT | [Pacote publicado](https://www.npmjs.com/package/@tailwindcss/oxide-linux-x64-musl/v/4.3.5) |
| @tailwindcss/oxide-wasm32-wasi | 4.3.5 | MIT | [Pacote publicado](https://www.npmjs.com/package/@tailwindcss/oxide-wasm32-wasi/v/4.3.5) |
| @tailwindcss/oxide-win32-arm64-msvc | 4.3.5 | MIT | [Pacote publicado](https://www.npmjs.com/package/@tailwindcss/oxide-win32-arm64-msvc/v/4.3.5) |
| @tailwindcss/oxide-win32-x64-msvc | 4.3.5 | MIT | [Pacote publicado](https://www.npmjs.com/package/@tailwindcss/oxide-win32-x64-msvc/v/4.3.5) |
| @tybys/wasm-util | 0.10.3 | MIT | [Pacote publicado](https://www.npmjs.com/package/@tybys/wasm-util/v/0.10.3) |
| @types/babel__core | 7.20.5 | MIT | [Pacote publicado](https://www.npmjs.com/package/@types/babel__core/v/7.20.5) |
| @types/babel__generator | 7.27.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/@types/babel__generator/v/7.27.1) |
| @types/babel__template | 7.4.4 | MIT | [Pacote publicado](https://www.npmjs.com/package/@types/babel__template/v/7.4.4) |
| @types/babel__traverse | 7.28.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/@types/babel__traverse/v/7.28.0) |
| @types/chai | 5.2.3 | MIT | [Pacote publicado](https://www.npmjs.com/package/@types/chai/v/5.2.3) |
| @types/deep-eql | 4.0.2 | MIT | [Pacote publicado](https://www.npmjs.com/package/@types/deep-eql/v/4.0.2) |
| @types/estree | 1.0.11 | MIT | [Pacote publicado](https://www.npmjs.com/package/@types/estree/v/1.0.11) |
| @vitest/expect | 4.1.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/@vitest/expect/v/4.1.0) |
| @vitest/mocker | 4.1.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/@vitest/mocker/v/4.1.0) |
| @vitest/pretty-format | 4.1.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/@vitest/pretty-format/v/4.1.0) |
| @vitest/runner | 4.1.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/@vitest/runner/v/4.1.0) |
| @vitest/snapshot | 4.1.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/@vitest/snapshot/v/4.1.0) |
| @vitest/spy | 4.1.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/@vitest/spy/v/4.1.0) |
| @vitest/utils | 4.1.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/@vitest/utils/v/4.1.0) |
| assertion-error | 2.0.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/assertion-error/v/2.0.1) |
| baseline-browser-mapping | 2.11.45 | Apache-2.0 | [Pacote publicado](https://www.npmjs.com/package/baseline-browser-mapping/v/2.11.45) |
| browserslist | 4.29.6 | MIT | [Pacote publicado](https://www.npmjs.com/package/browserslist/v/4.29.6) |
| caniuse-lite | 1.0.30001835 | CC-BY-4.0 | [Pacote publicado](https://www.npmjs.com/package/caniuse-lite/v/1.0.30001835) |
| chai | 6.3.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/chai/v/6.3.0) |
| convert-source-map | 2.0.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/convert-source-map/v/2.0.0) |
| csstype | 3.2.4 | MIT | [Pacote publicado](https://www.npmjs.com/package/csstype/v/3.2.4) |
| debug | 4.4.3 | MIT | [Pacote publicado](https://www.npmjs.com/package/debug/v/4.4.3) |
| detect-libc | 2.1.2 | Apache-2.0 | [Pacote publicado](https://www.npmjs.com/package/detect-libc/v/2.1.2) |
| electron-to-chromium | 1.5.513 | ISC | [Pacote publicado](https://www.npmjs.com/package/electron-to-chromium/v/1.5.513) |
| enhanced-resolve | 5.27.3 | MIT | [Pacote publicado](https://www.npmjs.com/package/enhanced-resolve/v/5.27.3) |
| es-module-lexer | 2.3.2 | MIT | [Pacote publicado](https://www.npmjs.com/package/es-module-lexer/v/2.3.2) |
| esbuild | 0.27.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/esbuild/v/0.27.7) |
| escalade | 3.2.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/escalade/v/3.2.0) |
| estree-walker | 3.0.3 | MIT | [Pacote publicado](https://www.npmjs.com/package/estree-walker/v/3.0.3) |
| expect-type | 1.4.0 | Apache-2.0 | [Pacote publicado](https://www.npmjs.com/package/expect-type/v/1.4.0) |
| fdir | 6.5.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/fdir/v/6.5.0) |
| fsevents | 2.3.3 | MIT | [Pacote publicado](https://www.npmjs.com/package/fsevents/v/2.3.3) |
| gensync | 1.0.0-beta.2 | MIT | [Pacote publicado](https://www.npmjs.com/package/gensync/v/1.0.0-beta.2) |
| graceful-fs | 4.2.12 | BlueOak-1.0.0 | [Pacote publicado](https://www.npmjs.com/package/graceful-fs/v/4.2.12) |
| jiti | 2.7.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/jiti/v/2.7.0) |
| js-tokens | 4.0.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/js-tokens/v/4.0.0) |
| jsesc | 3.1.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/jsesc/v/3.1.0) |
| json5 | 2.2.3 | MIT | [Pacote publicado](https://www.npmjs.com/package/json5/v/2.2.3) |
| lightningcss | 1.33.0 | MPL-2.0 | [Pacote publicado](https://www.npmjs.com/package/lightningcss/v/1.33.0) |
| lightningcss-android-arm64 | 1.33.0 | MPL-2.0 | [Pacote publicado](https://www.npmjs.com/package/lightningcss-android-arm64/v/1.33.0) |
| lightningcss-darwin-arm64 | 1.33.0 | MPL-2.0 | [Pacote publicado](https://www.npmjs.com/package/lightningcss-darwin-arm64/v/1.33.0) |
| lightningcss-darwin-x64 | 1.33.0 | MPL-2.0 | [Pacote publicado](https://www.npmjs.com/package/lightningcss-darwin-x64/v/1.33.0) |
| lightningcss-freebsd-x64 | 1.33.0 | MPL-2.0 | [Pacote publicado](https://www.npmjs.com/package/lightningcss-freebsd-x64/v/1.33.0) |
| lightningcss-linux-arm-gnueabihf | 1.33.0 | MPL-2.0 | [Pacote publicado](https://www.npmjs.com/package/lightningcss-linux-arm-gnueabihf/v/1.33.0) |
| lightningcss-linux-arm64-gnu | 1.33.0 | MPL-2.0 | [Pacote publicado](https://www.npmjs.com/package/lightningcss-linux-arm64-gnu/v/1.33.0) |
| lightningcss-linux-arm64-musl | 1.33.0 | MPL-2.0 | [Pacote publicado](https://www.npmjs.com/package/lightningcss-linux-arm64-musl/v/1.33.0) |
| lightningcss-linux-x64-gnu | 1.33.0 | MPL-2.0 | [Pacote publicado](https://www.npmjs.com/package/lightningcss-linux-x64-gnu/v/1.33.0) |
| lightningcss-linux-x64-musl | 1.33.0 | MPL-2.0 | [Pacote publicado](https://www.npmjs.com/package/lightningcss-linux-x64-musl/v/1.33.0) |
| lightningcss-win32-arm64-msvc | 1.33.0 | MPL-2.0 | [Pacote publicado](https://www.npmjs.com/package/lightningcss-win32-arm64-msvc/v/1.33.0) |
| lightningcss-win32-x64-msvc | 1.33.0 | MPL-2.0 | [Pacote publicado](https://www.npmjs.com/package/lightningcss-win32-x64-msvc/v/1.33.0) |
| lru-cache | 5.1.1 | ISC | [Pacote publicado](https://www.npmjs.com/package/lru-cache/v/5.1.1) |
| magic-string | 0.30.21 | MIT | [Pacote publicado](https://www.npmjs.com/package/magic-string/v/0.30.21) |
| magic-string | 1.5.3 | MIT | [Pacote publicado](https://www.npmjs.com/package/magic-string/v/1.5.3) |
| ms | 2.1.3 | MIT | [Pacote publicado](https://www.npmjs.com/package/ms/v/2.1.3) |
| nanoid | 3.3.20 | MIT | [Pacote publicado](https://www.npmjs.com/package/nanoid/v/3.3.20) |
| node-releases | 2.0.70 | MIT | [Pacote publicado](https://www.npmjs.com/package/node-releases/v/2.0.70) |
| obug | 2.2.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/obug/v/2.2.1) |
| pathe | 2.0.3 | MIT | [Pacote publicado](https://www.npmjs.com/package/pathe/v/2.0.3) |
| picocolors | 1.1.1 | ISC | [Pacote publicado](https://www.npmjs.com/package/picocolors/v/1.1.1) |
| picomatch | 4.0.7 | MIT | [Pacote publicado](https://www.npmjs.com/package/picomatch/v/4.0.7) |
| postcss | 8.5.35 | MIT | [Pacote publicado](https://www.npmjs.com/package/postcss/v/8.5.35) |
| react-refresh | 0.18.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/react-refresh/v/0.18.0) |
| reselect | 5.4.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/reselect/v/5.4.0) |
| rollup | 4.71.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/rollup/v/4.71.1) |
| scheduler | 0.27.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/scheduler/v/0.27.0) |
| semver | 6.3.2 | ISC | [Pacote publicado](https://www.npmjs.com/package/semver/v/6.3.2) |
| siginfo | 2.0.0 | ISC | [Pacote publicado](https://www.npmjs.com/package/siginfo/v/2.0.0) |
| source-map-js | 1.3.0 | BSD-3-Clause | [Pacote publicado](https://www.npmjs.com/package/source-map-js/v/1.3.0) |
| stackback | 0.0.2 | MIT | [Pacote publicado](https://www.npmjs.com/package/stackback/v/0.0.2) |
| std-env | 4.3.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/std-env/v/4.3.0) |
| tapable | 2.3.6 | MIT | [Pacote publicado](https://www.npmjs.com/package/tapable/v/2.3.6) |
| tinybench | 2.9.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/tinybench/v/2.9.0) |
| tinyexec | 1.5.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/tinyexec/v/1.5.1) |
| tinyglobby | 0.2.17 | MIT | [Pacote publicado](https://www.npmjs.com/package/tinyglobby/v/0.2.17) |
| tinyrainbow | 3.2.1 | MIT | [Pacote publicado](https://www.npmjs.com/package/tinyrainbow/v/3.2.1) |
| tslib | 2.8.1 | 0BSD | [Pacote publicado](https://www.npmjs.com/package/tslib/v/2.8.1) |
| update-browserslist-db | 1.4.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/update-browserslist-db/v/1.4.0) |
| use-sync-external-store | 1.7.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/use-sync-external-store/v/1.7.0) |
| why-is-node-running | 2.3.0 | MIT | [Pacote publicado](https://www.npmjs.com/package/why-is-node-running/v/2.3.0) |
| yallist | 3.1.1 | ISC | [Pacote publicado](https://www.npmjs.com/package/yallist/v/3.1.1) |

## Ferramentas de CI (GitHub Actions)

As actions ficam fixadas por SHA de commit em [.github/workflows/ci.yml](.github/workflows/ci.yml).

| Action | Versão | Licença | Origem |
| --- | --- | --- | --- |
| actions/checkout | v7.0.1 (`3d3c42e5aac5ba805825da76410c181273ba90b1`) | MIT | [Repositório oficial](https://github.com/actions/checkout/tree/3d3c42e5aac5ba805825da76410c181273ba90b1) |
| actions/cache | v6.1.0 (`55cc8345863c7cc4c66a329aec7e433d2d1c52a9`) | MIT | [Repositório oficial](https://github.com/actions/cache/tree/55cc8345863c7cc4c66a329aec7e433d2d1c52a9) |
| actions/setup-node | v7.2.0 (`8fccf151e3ba8038c300f83b40c8fd1e94f9c5ce`) | MIT | [Repositório oficial](https://github.com/actions/setup-node/tree/8fccf151e3ba8038c300f83b40c8fd1e94f9c5ce) |
