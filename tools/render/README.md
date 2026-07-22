# tools/render

Headless render of the effect pipeline. `effects.c` and `warp.c` are
integer-only and free of kernel state in their hot paths, so they compile
straight into a userspace binary behind the header shim in `shim/`, which
stubs the handful of kernel facilities they touch (`kvmalloc`, `min/max`,
the `phos_state` layout). No kernel, no VM.

```
make            # builds ./render against ../../effects.c ../../warp.c
./render trinitron out.png [frames]
./render bypass out.png
```

Presets: `bypass`, `off`, `trinitron`, `vt220`, `navi`. `frames` (default 1)
runs the pipeline repeatedly so phosphor persistence accumulates. Output is
a PNG via ImageMagick.

This is a smoke test and a knob-tuning aid, not a substitute for running the
module: it exercises the same math the worker runs, but none of the fbdev,
locking, or output-target code.
