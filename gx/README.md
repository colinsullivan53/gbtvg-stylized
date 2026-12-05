# GX core

The GX core reads the Wii graphics command stream and keeps a copy of the GPU state.
The runtime renderer uses it. It does not draw. It gives vertices, textures and shader text to the renderer.

## Files

| File | Use |
|---|---|
| `gx_state.h` | Public API, state struct and enums |
| `gx_internal.h` | The context struct that the `.c` files share |
| `gx_state.c` | Context, CP, XF and BP register writes, TLUT loads to TMEM |
| `gx_fifo.c` | Command parser for the gather pipe and for display lists |
| `gx_vtx.c` | Vertex loader (VCD and VAT), primitives to index lists |
| `gx_tex.c` | Texture decode to linear RGBA8 |
| `gx_tev.c` | TEV state to GLSL 330 fragment shader text |
| `gx_selftest.c` | Unit checks on streams made by hand |

The vertex loader, the texture decode and the TEV generator use rules from Dolphin VideoCommon (GPL-2.0-or-later).
Each of these files names its Dolphin source on line 2.

## Tests

```sh
sh gx/build.sh
gx/out/gx_selftest
```

The result is `selftest: 69/69 checks passed`. `WRAP` is an optional prefix for gcc, for example `WRAP="nice -n 19"`.
