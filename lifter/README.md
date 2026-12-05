# Lifter

The lifter translates the game code in `main.dol` (RGQE70) from PowerPC to C.
Each game function becomes one C function, `fn_80xxxxxx(ppc_ctx *ctx, uint8_t *mem)`.
The installer runs the lifter on the player's disc. The output is not in this repo.

## Use

```sh
python3 lifter/ppc2c_v3.py --dol PATH/TO/main.dol --out OUTDIR
```

The output is about 50 C files (57 MB), `funcs.h`, `lookup.c` and `stats.json`.
`--funcs` lifts only the functions that you give. `--closure` adds every function that they call.

## Files

| Path | Use |
|---|---|
| `ppc2c.py` | DOL reader, instruction decoder and C emitter |
| `ppc2c_v2.py` | Whole-program lift: jump tables, mid-function entries, dispatch, mod hooks |
| `ppc2c_v3.py` | The lifter that the installer uses. It adds hardware access, the exact Gekko FPU and mid hooks. |
| `hooks.txt` | Mod hooks: functions that a mod can replace, and hooks before an instruction |
| `runtime/` | Headers and default functions that the lifted code needs |
| `data/` | Tables for this `main.dol` only: function addresses and names, jump tables, code pointers, MMIO pointers |
| `tests/` | Tests that compare lifted functions with C references |

`ppc2c_v3.py` uses code from `ppc2c.py` and `ppc2c_v2.py`.

## Tests

The tests need the `main.dol` from your disc. `WRAP` puts a prefix before each command, for example `nice -n 19`.

```sh
DOL=PATH/TO/main.dol sh lifter/tests/run_oracle_v3.sh   # lifted functions against C references
DOL=PATH/TO/main.dol sh lifter/tests/hook_test_v3.sh    # function replacement and mid hooks
sh lifter/tests/run_fpu_oracle.sh                       # FPU instructions against exact references
sh lifter/tests/build_v3.sh OUTDIR                      # compiles a full lift and checks the dispatch table
```
