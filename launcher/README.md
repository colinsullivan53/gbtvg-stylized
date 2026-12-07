# Launcher

`gblaunch.exe` is the Windows start window for `gbwii.exe`.
It checks the disc, starts the game alone or in co-op, and opens the saves, the key bindings and the logs.

## Files

| File | Use |
|---|---|
| `gblaunch.c` | The window and its actions |
| `lskin.c`, `lskin.h` | Dark theme: colours, fonts, shapes drawn with GDI+ |
| `lcore.c`, `lcore.h` | Logic without Win32: settings file edits, the `gbwii.exe` arguments, the host list |
| `discid.c`, `discid.h` | Reads the game ID and revision from an ISO or WBFS file |
| `gblaunch.rc`, `gblaunch.manifest`, `gblaunch.ico` | Icon and manifest. `mkicon.py` draws the icon. |
| `build_gblaunch.sh` | Cross-compiles `gblaunch.exe` with mingw-w64. The installer does the same step. |
| `lcore_test.c`, `discid_test.c` | Tests that run on Linux |

## Tests

```sh
gcc -O2 -Wall -o lcore_test launcher/lcore_test.c launcher/lcore.c && ./lcore_test
gcc -O2 -Wall -o discid_test launcher/discid_test.c launcher/discid.c && ./discid_test GAME.wbfs
```
