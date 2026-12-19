# Vocal stem separation (optional, build from source)

Basic Pitch struggles with dense mixes: it hears bass and accompaniment as notes. This optional feature runs the audio
through [HTDemucs](https://github.com/facebookresearch/demucs) first, keeps only the vocal stem, and gives *that* to
Basic Pitch. On the pop mix it was developed on, that turned about three simultaneous notes per moment into a single clean melody line.

It is **not part of the released builds**: the model is 205 MB and needs Apple Silicon. You opt in by building it
yourself. Without it AudioRoll builds and runs exactly as before and the "Separate vocals" option never appears.

## Requirements

- An Apple Silicon Mac. Intel Macs cannot use this: the CMake option refuses to configure for `x86_64`.
- Python 3.12 (what this was developed with). PyTorch 2.7, which coremltools needs, has no wheels for the newest Pythons.
- Room for the Python tools (PyTorch is a few GB) and the 205 MB model.

## 1. Convert the model

HTDemucs' weights are downloaded by the `demucs` package the first time you run this (MIT licence, from Meta). Only the
real-valued network is converted; the STFT around it is C++ in `src/stem_separator.cpp`.

```sh
uv venv --python 3.12 .venv-stems        # or: python3.12 -m venv .venv-stems
uv pip install --python .venv-stems/bin/python -r tools/stems/requirements.txt
.venv-stems/bin/python tools/stems/convert_htdemucs.py
```

That writes `src/models/htdemucs/htdemucs_core.mlpackage` (git-ignored). Use `--out` to put it elsewhere and
`--precision fp16` for a half-size model; fp16 is far less exact, so fp32 is the default.

## 2. Build AudioRoll with it

```sh
cmake -S . -B build -DAUDIOROLL_STEM_SEPARATION=ON
cmake --build build --target AudioRoll
```

If the model is somewhere else, add `-DAUDIOROLL_STEM_MODEL=/path/to/htdemucs_core.mlpackage`. The model is compiled
with `coremlcompiler` and copied into `AudioRoll.app`.

## 3. Use it

Pick **Basic Pitch**, then turn on **Separate vocals**. The first analysis of a track takes a little longer (about ten
seconds for a 4.5-minute song on the Mac it was developed on); the separated stem is kept in memory while the track is open, so
switching vocal options or voices afterwards is instant.

## Files

| File | What it is |
| --- | --- |
| `htdemucs_core.py` | The network core split away from HTDemucs' STFT, so the core converts to CoreML. |
| `convert_htdemucs.py` | Converts that core to an `.mlpackage`. |
| `separate_coreml.py` | A Python reference that runs the same model through CoreML, for comparing with the C++ (needs `soundfile`). Usage: `separate_coreml.py <model.mlpackage> <in.wav> <out.wav> [all\|cpu\|gpu\|ane]`; pass `torch` as the model to run plain PyTorch. |
