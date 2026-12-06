# Runtime

The runtime replaces the Wii hardware and system software for the lifted game code.
It loads `main.dol`, starts the lifted code at `__start` and runs the game threads.
It does the graphics (OpenGL 3.3 or the CPU), sound, disc access, saves and controls. It also adds the PC options, the PC camera and co-op.
The installer compiles the runtime with the lifted code. It runs on Linux and on 64-bit Windows.

## Files

| Path | Use |
|---|---|
| `src/` | The runtime source |
| `include/ppc_ctx.h` | The lifter context header. Loads and stores to hardware addresses go to `src/mmio.c`. |
| `input_bindings.txt` | The default key and gamepad bindings. The PC settings screen (F10) writes this file. |
| `tools/extract_orig.py` | Fills the `// BEGIN ORIG` blocks from the lift. The installer runs it. |
| `tools/mp_hashcmp.py`, `tools/hashgate.sh` | Compare the RAM hashes of two deterministic runs |
| `tools/prof_report.py` | Profile report of a `GBWII_PROF` file, with function names |
| `tools/gbdis.py` | Disassembly of an address range of `main.dol` (needs capstone) |
| `tests/*.txt` | Input scripts for `--input-script` |
| `tests/test_motion.c`, `tests/test_wiimote.c` | Offline tests of the motion and Wii Remote input code |

## ORIG blocks

Some runtime files replace a game function and call the original function from it.
The original is lifted game code, so it is not in this repo. The block between `// BEGIN ORIG` and `// END ORIG` is empty here.
At install, `extract_orig.py` copies the lifted function into the block from your own lift.

## Options

| Option | Use |
|---|---|
| `--root DIR` | The folder that holds `extracted/sys/main.dol`. The default is the folder of the exe. |
| `--ini FILE` | The settings file. The default is `gbwii.ini` next to the exe. |
| `--bindings FILE` | The bindings file |
| `--input-script FILE` | Play key presses from a script |
| `--local-coop` | Two players on one PC |
| `--gfx soft\|gl` | The renderer |
| `-v` | More log output |
