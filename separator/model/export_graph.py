"""Exports the htdemucs graph without any trained weight.

Never opens the checkpoint: the model is built from the published hyperparameters with random values, which are then
dropped. What is left is the graph, plus the name and shape of each parameter.
"""
import hashlib
import sys
from fractions import Fraction

import numpy as np
import onnx
import torch
from demucs.htdemucs import HTDemucs
from einops import rearrange


class HTDemucsCore(torch.nn.Module):
    """HTDemucs.forward of Demucs (MIT, Meta Platforms) between _magnitude and _mask.

    The spectrum stays outside, because ONNX has no complex numbers: SegmentSpectrum.cpp makes it.
    """

    def __init__(self, model: torch.nn.Module) -> None:
        super().__init__()
        self.model = model

    def forward(self, xt: torch.Tensor, x: torch.Tensor) -> tuple[torch.Tensor, torch.Tensor]:
        m = self.model
        B, C, Fq, T = x.shape

        mean = x.mean(dim=(1, 2, 3), keepdim=True)
        std = x.std(dim=(1, 2, 3), keepdim=True)
        x = (x - mean) / (1e-5 + std)

        meant = xt.mean(dim=(1, 2), keepdim=True)
        stdt = xt.std(dim=(1, 2), keepdim=True)
        xt = (xt - meant) / (1e-5 + stdt)

        saved = []
        saved_t = []
        lengths = []
        lengths_t = []
        for idx, encode in enumerate(m.encoder):
            lengths.append(x.shape[-1])
            inject = None
            if idx < len(m.tencoder):
                lengths_t.append(xt.shape[-1])
                tenc = m.tencoder[idx]
                xt = tenc(xt)
                if not tenc.empty:
                    saved_t.append(xt)
                else:
                    inject = xt
            x = encode(x, inject)
            if idx == 0 and m.freq_emb is not None:
                frs = torch.arange(x.shape[-2], device=x.device)
                emb = m.freq_emb(frs).t()[None, :, :, None].expand_as(x)
                x = x + m.freq_emb_scale * emb
            saved.append(x)

        if m.crosstransformer:
            if m.bottom_channels:
                b, c, f, t = x.shape
                x = rearrange(x, "b c f t-> b c (f t)")
                x = m.channel_upsampler(x)
                x = rearrange(x, "b c (f t)-> b c f t", f=f)
                xt = m.channel_upsampler_t(xt)

            x, xt = m.crosstransformer(x, xt)

            if m.bottom_channels:
                x = rearrange(x, "b c f t-> b c (f t)")
                x = m.channel_downsampler(x)
                x = rearrange(x, "b c (f t)-> b c f t", f=f)
                xt = m.channel_downsampler_t(xt)

        for idx, decode in enumerate(m.decoder):
            skip = saved.pop(-1)
            x, pre = decode(x, skip, lengths.pop(-1))
            offset = m.depth - len(m.tdecoder)
            if idx >= offset:
                tdec = m.tdecoder[idx - offset]
                length_t = lengths_t.pop(-1)
                if tdec.empty:
                    pre = pre[:, :, 0]
                    xt, _ = tdec(pre, None, length_t)
                else:
                    skip = saved_t.pop(-1)
                    xt, _ = tdec(xt, skip, length_t)

        S = len(m.sources)
        x = x.view(B, S, -1, Fq, T)
        x = x * std[:, None] + mean[:, None]

        xt = xt.view(B, S, -1, xt.shape[-1])
        xt = xt * stdt[:, None] + meant[:, None]
        return x, xt


# As published with the model.
HYPERPARAMETERS = dict(
    sources=["drums", "bass", "other", "vocals"], audio_channels=2, samplerate=44100, segment=Fraction(39, 5),
    channels=48, growth=2, nfft=4096, wiener_iters=0, end_iters=0, wiener_residual=False, cac=True, depth=4,
    rewrite=True, multi_freqs=[], multi_freqs_depth=3, freq_emb=0.2, emb_scale=10, emb_smooth=True, kernel_size=8,
    stride=4, time_stride=2, context=1, context_enc=0, norm_starts=4, norm_groups=4, dconv_mode=3, dconv_depth=2,
    dconv_comp=8, dconv_init=1e-3, bottom_channels=512, t_layers=5, t_hidden_scale=4.0, t_heads=8, t_dropout=0.02,
    t_layer_scale=True, t_gelu=True, t_emb="sin", t_max_positions=10000, t_max_period=10000.0, t_weight_pos_embed=1.0,
    t_norm_in=True, t_norm_in_group=False, t_group_norm=False, t_norm_first=True, t_norm_out=True,
    t_cross_first=False, rescale=0.1)

seed, out = int(sys.argv[1]), sys.argv[2]
torch.set_num_threads(3)
torch.manual_seed(seed)
model = HTDemucs(**HYPERPARAMETERS).eval()
# Every value must be unique, because the exporter merges parameters that are equal.
with torch.no_grad():
    for p in model.state_dict().values():
        p.copy_(torch.rand_like(p))
length = int(model.segment * model.samplerate)
mix = torch.zeros(1, 2, length)
torch.backends.mha.set_fastpath_enabled(False)
with torch.no_grad():
    spec = model._magnitude(model._spec(mix))
    torch.onnx.export(HTDemucsCore(model).eval(), (mix, spec), out, opset_version=17, do_constant_folding=False,
                      input_names=["input_time", "input_spec"], output_names=["output_spec", "output_time"])

graph = onnx.load(out)
names = {"model." + n: tuple(p.shape) for n, p in model.state_dict().items()}
kept, offset = [], 0
for t in graph.graph.initializer:
    if t.name not in names:
        kept.append((t.name, list(t.dims)))
        continue
    assert tuple(t.dims) == names.pop(t.name) and t.data_type == onnx.TensorProto.FLOAT
    size = 4
    for d in t.dims:
        size *= d
    t.ClearField("raw_data")
    t.ClearField("float_data")
    t.data_location = onnx.TensorProto.EXTERNAL
    for key, value in (("location", "htdemucs.data"), ("offset", offset), ("length", size)):
        entry = t.external_data.add()
        entry.key, entry.value = key, str(value)
    offset += size
assert not names and not kept, (names, kept)


def constant(name, value):
    return onnx.helper.make_node("Constant", [], [name], name=name, value=onnx.numpy_helper.from_array(value, name))


# The table of sines for both axes repeats every row or column, so it is stored once and expanded at load.
for i, node in enumerate(graph.graph.node):
    if node.op_type == "Constant" and list(node.attribute[0].t.dims) == [512, 8, 336]:
        table = onnx.numpy_helper.to_array(node.attribute[0].t)
        out0 = node.output[0]
        wide, tall = table[:256, :1, :], table[256:, :, :1]
        assert (np.concatenate([np.broadcast_to(wide, (256, 8, 336)), np.broadcast_to(tall, (256, 8, 336))])
                == table).all()
        new = [constant(out0 + "_wide", wide.copy()), constant(out0 + "_tall", tall.copy()),
               constant(out0 + "_shape", np.array([256, 8, 336], np.int64))]
        for part in ("_wide", "_tall"):
            new.append(onnx.helper.make_node("Expand", [out0 + part, out0 + "_shape"], [out0 + part + "_full"],
                                             name=out0 + part + "_expand"))
        new.append(onnx.helper.make_node("Concat", [out0 + "_wide_full", out0 + "_tall_full"], [out0], axis=0,
                                         name=out0 + "_concat"))
        nodes = list(graph.graph.node)
        nodes[i:i + 1] = new
        del graph.graph.node[:]
        graph.graph.node.extend(nodes)
        break
else:
    raise SystemExit("sine table not found")
graph.doc_string = ""
for node in graph.graph.node:
    node.doc_string = ""
with open(out, "wb") as file:
    file.write(graph.SerializeToString(deterministic=True))
print(hashlib.sha256(open(out, "rb").read()).hexdigest())
