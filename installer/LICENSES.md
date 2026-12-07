# Installer licences

The installer downloads these tools during the install. They are not in this repo. Each one runs as a separate program.

| Tool | Version | Use | Licence |
|---|---|---|---|
| Python, embeddable package | 3.12.10 | runs `install.py`, the lifter and `extract_orig.py` | PSF-2.0 (GPL-compatible) |
| w64devkit (x64) | 2.11.0 | GCC 16.2, binutils, mingw-w64 (MSVCRT, winpthreads) | Unlicense; GCC and binutils GPL-3.0; mingw-w64 runtime ZPL, MIT, BSD |
| wit (Cygwin build) | 3.05a | extracts the disc when no key file is given | GPL-2.0; Cygwin DLLs LGPL-3.0 |
| SDL 3, mingw package | 3.4.18 | `SDL3.dll` for gamepads in the Windows build | zlib |

The game exe takes code from these sources:

| Source | Licence |
|---|---|
| runtime, gx, lifter, launcher, installer | GPL-3.0-or-later |
| `ppc_fpu.h` (from Dolphin) | GPL-2.0-or-later |
| Dear ImGui | MIT |
| SDL 3 | zlib |
| SMAA | MIT |
| stb_image, stb_image_write | MIT or public domain |
| libgcc, libstdc++ (static) | GPL-3.0 with the GCC Runtime Library Exception |
| mingw-w64 CRT, winpthreads | ZPL, MIT, BSD (`COPYING.MinGW-w64-runtime.txt`, copied to `gbwii\licenses\`) |

