# Amostras MP3 sintéticas de teste (`media/testdata/`)

O FFmpeg compilado no projeto não inclui codificador MP3 externo (`libmp3lame` só entra na exportação, F1-9), por isso estas três amostras MP3 sintéticas pequenas ficam versionadas para cobrir a decodificação de MP3 nos testes automáticos (`media.*`).

## Licença

Todo o áudio desta pasta foi gerado por código matemático (senoides e impulso janelado) especificamente para os testes do deejAi e é disponibilizado sob **CC0-1.0** (domínio público). Nenhuma gravação ou música comercial é utilizada.

## Arquivos

| Arquivo | Tamanho | Conteúdo sintético | Uso nos testes |
| --- | --- | --- | --- |
| `sine_440hz_44100_stereo.mp3` | ~17 KiB | 1,0 s, 44,1 kHz, estéreo: senoide 440 Hz no canal esquerdo e 880 Hz no direito, amplitude 0,5 (-6 dBFS) | Decodificação MP3 estéreo, reamostragem 44,1 → 48 kHz, frequência, amplitude, duração e SHA-256 |
| `click_44100_mono.mp3` | ~9 KiB | 0,5 s, 44,1 kHz, mono: silêncio com impulso Hann estreito centrado na amostra 4410 (100,0 ms), com cabeçalho Xing/Info LAME de preparo/enchimento (`encoder delay` / `padding`) | Alinhamento de clique, remoção de atraso/enchimento do codificador (encoder delay/padding), truncamento e corrupção no meio |
| `sine_660hz_48000_mono.mp3` | ~6 KiB | 0,3 s, 48 kHz, mono: senoide 660 Hz, amplitude 0,5 | Concatenado com `click_44100_mono.mp3` nos testes de mudança de taxa de amostragem no meio do fluxo |

## Receita de geração

Gerados por [generate_mp3_fixtures.py](generate_mp3_fixtures.py) em ambiente temporário local (fora do repositório), usando `ffmpeg` 9.0.2 (`ffmpeg-win-x86_64-v9.0.2.exe` do pacote Python `imageio-ffmpeg`, compilação `www.gyan.dev`, com `libmp3lame` / `Lavc63.1`):

```bash
python media/testdata/generate_mp3_fixtures.py <caminho-do-ffmpeg-com-libmp3lame> media/testdata
```
