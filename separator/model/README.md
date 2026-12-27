# Grafo do htdemucs

`htdemucs-graph.onnx` diz quais contas o separador faz, na ordem certa. Ele não tem nenhum peso: os 533 parâmetros aparecem só com nome e tamanho, e os valores chegam em tempo de execução, do arquivo oficial que o usuário tiver ([ADR 0015](../../docs/adr/0015-stems-com-demucs.md)). O teste `separator.model` confere isso a cada build, e também o SHA-256 abaixo, porque um valor poderia se esconder em outra parte do arquivo. Ao trocar o grafo, atualize o SHA-256 e procure valores nele.

- **Origem:** `export_graph.py`, que monta o modelo a partir do código do Demucs 4.0.1 (MIT, em `LICENSE-demucs.txt`) com valores aleatórios e depois os descarta. O script nunca abre o arquivo de pesos.
- **SHA-256:** `8554af51111c7588c73f9bf209c3098df47bf36b1a2ab01dc80fb7669c292017`. Sementes diferentes dão o mesmo arquivo.
- **Para gerar de novo:** em um ambiente Python 3 com `demucs==4.0.1`, `torch==2.5.1+cpu`, `onnx==1.17.0` e `numpy==1.26.4`, rode `python separator/model/export_graph.py 1 separator/model/htdemucs-graph.onnx`. Python não entra no app nem no build.

Os pesos oficiais são só para uso pessoal e de pesquisa. Eles nunca entram no repositório, na CI nem no instalador.
