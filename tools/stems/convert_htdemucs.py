#!/usr/bin/env python3
"""Converts the HTDemucs network core to a CoreML .mlpackage for AudioRoll's optional vocal stem separation.

The STFT / iSTFT / chunking stay in C++ (src/stem_separator.cpp); only the real-valued network is converted. See
tools/stems/README.md for the environment this needs and how to build AudioRoll with the result.
"""
import argparse
import sys
from pathlib import Path

import coremltools as ct
import torch
from demucs.pretrained import get_model

sys.path.insert(0, str(Path(__file__).resolve().parent))
from htdemucs_core import HTDemucsCore  # noqa: E402

DEFAULT_OUT = Path(__file__).resolve().parents[2] / "src/models/htdemucs/htdemucs_core.mlpackage"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", type=Path, default=DEFAULT_OUT, help=f"where to write the .mlpackage (default {DEFAULT_OUT})")
    parser.add_argument("--precision", choices=["fp32", "fp16"], default="fp32",
                        help="fp32 (default, 205 MB) matches PyTorch to ~69 dB; fp16 (103 MB) is much less exact")
    args = parser.parse_args()

    if not torch.__version__.startswith("2.7"):
        print(f"warning: coremltools is tested with torch 2.7; this is {torch.__version__} and may fail", file=sys.stderr)

    # The fused attention fast path has no CoreML conversion.
    torch.backends.mha.set_fastpath_enabled(False)
    model = get_model("htdemucs").models[0].eval()
    assert list(model.sources) == ["drums", "bass", "other", "vocals"], model.sources
    segment = int(model.segment * model.samplerate)
    frames = -(-segment // model.hop_length)
    print(f"htdemucs: segment {segment} samples, {frames} frames, vocals is source 3")

    core = HTDemucsCore(model).eval()
    mag = torch.randn(1, 4, model.nfft // 2, frames)
    mix = torch.randn(1, 2, segment) * 0.1
    with torch.no_grad():
        traced = torch.jit.trace(core, (mag, mix), check_trace=False)

    ml = ct.convert(
        traced,
        inputs=[ct.TensorType("mag", shape=mag.shape), ct.TensorType("mix", shape=mix.shape)],
        outputs=[ct.TensorType("x"), ct.TensorType("xt")],
        convert_to="mlprogram",
        compute_precision=ct.precision.FLOAT16 if args.precision == "fp16" else ct.precision.FLOAT32,
        minimum_deployment_target=ct.target.macOS14,
    )
    args.out.parent.mkdir(parents=True, exist_ok=True)
    ml.save(str(args.out))
    print(f"saved {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
