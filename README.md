# phosphene

CRT post-processing for the Linux framebuffer console. Scanlines, phosphor
persistence, barrel warp, chromatic aberration, vignette and bloom, applied
to fbcon in real time on the CPU. No GPU, no shader, no userspace.

![left: a raw console. right: the same frame through the trinitron preset](docs/shot.png)

Left is a plain fbcon. Right is the same frame through the `trinitron`
preset. Both are renders of the actual pipeline against a synthetic console
(`tools/render`), not a hardware photo. Put a real one here.

Every other CRT effect is a GPU shader in a terminal emulator. This one runs
below userspace, so it also covers single-user mode, early boot, and the bare
TTY you land on when your session dies.

## turning it off

It costs CPU. The pipeline is integer-only and only touches dirty rows, but a
full-frame recompose at 1080p is real work, and persistence and bloom force
full frames while anything is still glowing. `cat stats` shows the bill.

Three independent kill switches, because if the effect makes the console
unreadable you may not be able to use the other two:

- `echo 0 > /sys/kernel/phosphene/enabled` (`just off`). Next frame is a
  plain dirty-region memcpy; no effect code runs.
- `alt-sysrq-a` toggles bypass blind from the keyboard. Key is `sysrq_key=`
  (default `a`, `0` to not register).
- `enable_timeout=N` arms a dead-man timer: enabling reverts to bypass after
  N seconds unless something writes `keepalive`. Off by default. Arm it
  before trying a preset on hardware you can't blind-recover.

Failures fall back to bypass rather than a black screen: bad knob values are
rejected at the sysfs boundary and a failed LUT rebuild keeps the old table.
`just unload` restores the console from any state.

## using it

```
just build              # kbuild against /lib/modules/$(uname -r)/build
just load               # insmod, modparams as args
just bind 1             # map console 1 (or all: just bind) to phosphene
just on / off / toggle  # bypass switch
just preset vt220       # switch preset live
just set curvature 40   # any sysfs knob
just stats              # watch the cost
just unload             # unmap, rmmod
```

Boot params: `enabled`, `output_fb`, `preset`, `refresh_hz`, `sysrq_key`,
`mode`. Everything else is live under `/sys/kernel/phosphene/`:

| knob                 | range      | notes                                    |
|----------------------|------------|------------------------------------------|
| `enabled`            | 0/1        | bypass vs effects, next frame            |
| `keepalive`          | write-only | feeds the dead-man timer                 |
| `enable_timeout`     | 0..600 s   | 0 disarms it                             |
| `preset`             | string     | `off` `trinitron` `vt220` `navi`         |
| `scanline_intensity` | 0..256     | odd-row darkening                        |
| `mask`               | 0..2       | off / aperture grille / slot mask        |
| `persistence`        | 0..255     | phosphor decay per frame                 |
| `curvature`          | -128..127  | barrel (+) / pincushion (-), rebuilds LUT|
| `aberration`         | 0..64      | radial rgb spread                        |
| `vignette`           | 0..256     | edge darkening                           |
| `bloom`              | 0..255     | highlight glow, the expensive one        |
| `flicker`            | 0..64      | per-frame brightness noise               |
| `refresh_hz`         | 1..240     | worker rate, quantized to jiffies        |
| `stats`              | read-only  | frames, drops, pass time, mode           |

Presets carry a color matrix, so a mono tube is one knob: `trinitron` is a
color grille with subtle warp, `vt220` is green phosphor with heavy
scanlines and long persistence, `navi` is amber with bloom and flicker.
Preset and LUT rebuilds happen off the hot path and swap under a lock.

## trying it

`just render trinitron out.png` needs no kernel at all: `effects.c` and
`warp.c` are integer-only, so `tools/render` builds them in userspace behind
a header shim and dumps a PNG per preset. Fast way to eyeball a knob.

`just demo` (`nix run .#vm`) boots a NixOS VM with the module preloaded and
the console mapped. `just vm` is the non-Nix path: a qemu VM with the `.ko`
shared in over 9p (mind the vermagic, build it in the guest). `just shot`
grabs `/dev/fb0` to a PNG.

## how it works

The module registers a virtual framebuffer (`phosphenefb`, XRGB8888, vmalloc).
fbcon draws through the fbdev accel ops, not mmap, so it wraps
`fillrect`/`copyarea`/`imageblit` to record dirty rows (`fb_deferred_io`
catches mmap writers too). A throttled worker takes the dirty band, runs the
pipeline into a compose buffer, and blits to the real scanout.

Everything is fixed-point; the worker never touches FP. Warp coords (Q12.4,
bilinear) and the vignette field are precomputed per preset; aberration
scales the R/B taps off the same LUT around the optical center; scanline and
mask are small per-row/column tables. The LUT records each row's source span,
so a dirty input band maps to the smallest output band to recompose.
Persistence (`out = max(cur, prev * decay)`) and bloom spill outside the band
and force full frames while active; once the phosphor decays the worker parks
at zero cost.

Reaching the scanout, by `output_fb`:

- `fbN` writes through the target fbdev's `screen_base` (efifb, vesafb,
  simplefb). The open file pins the driver.
- `sysfb` maps the firmware BOOTFB region directly, for simpledrm where the
  fbdev emulation's `screen_base` goes nowhere.
- `auto` tries fb0 then sysfb.

`mode=inplace` skips the virtual fb: it swaps only the target's three draw
ops (under `console_lock`) into a private, unregistered `fb_info` on our
shadow. No `con2fbmap`, no second device. Raw `/dev/fbN` writes and mmap hit
the scanout directly and are not processed.

### limits

- XRGB8888 32bpp only. 16bpp is a TODO.
- `rmmod` needs consoles mapped away first (`just unload`); the con2fb
  binding holds a module ref.
- `refresh_hz` is jiffy-quantized, so 60 Hz on a HZ=100 kernel is a lie. The
  console doesn't care.
- 1080p full recompose with aberration is a few ms of one core. It's a vibe,
  not a renderer.

## nix

```nix
inputs.phosphene.url = "github:vmfunc/phosphene";
# host config
imports = [ inputs.phosphene.nixosModules.default ];
hardware.phosphene = { enable = true; preset = "vt220"; };
```

The module builds against `boot.kernelPackages` and drops the modprobe.d
params. `nix develop` has the full justfile toolchain; `nix build .#phosphene`
builds it, `.#phosphene-6_6` / `-6_12` / `-latest` pin a series, and
`lib.mkPhosphene pkgs linuxPackages_zen` handles the rest. Non-Nix: `dkms add
.`, headers plus `CONFIG_FB` / `CONFIG_FB_DEFERRED_IO` / `FB_SYS_*`.

Targets 6.6 LTS and up. Version-gated: `u8` sysrq handler (6.4+),
`fb_deferred_io_mmap` (5.19+), `timer_delete_sync` (6.2+). CI builds 6.6,
6.12 and latest.

## non-goals

- Not a DRM/KMS plane or writeback compositor. fbdev/fbcon only. DRM
  writeback is the clean way to do this on a modern stack; future work.
- Not for Wayland. Your compositor never touches fbcon; use a shader there.
- Not fast enough for gaming, on purpose.

GPL-2.0.
