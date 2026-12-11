# Installer

The installer makes a `gbwii` folder that you can play from your own Wii disc.
The lifted game code is made from your disc, on your PC. The installer contains no game code, no game data and no Wii key.

## Steps

| Step | What it does | Tool |
|---|---|---|
| disc | Checks the disc ID (RGQE70, revision 1) and extracts `sys\` and `files\`. Checks the SHA-256 of `main.dol`. | `gbdisc` with a key file, or wit |
| lift | Translates `main.dol` to C in `build\gen\` (51 files, 57 MB). | `lifter/ppc2c_v3.py` |
| runtime sources | Copies the runtime sources to `build\rt\`. Fills each `// BEGIN ORIG` block from the new lift. | `runtime/tools/extract_orig.py` |
| compile | Compiles the runtime, Dear ImGui and the lifted files in parallel, then links them. | gcc |
| launcher | Compiles `gblaunch.exe` (Windows only). | gcc, windres |
| layout | Copies `gblaunch.exe` and the licences to `gbwii\`. Copies the exe, `SDL3.dll`, `input_bindings.txt` and `assets\prompts\` to `gbwii\game\` (on Linux, to `gbwii\`). | |

The installer does not do a completed step again. After a cancel or a failure, Retry starts at the step that stopped.
If `input_bindings.txt` is already there, the installer keeps it.

## Disc and keys

The Wii disc is encrypted. The installer does not contain the Wii common key. You can read the disc in two ways:

1. Key file. `gbdisc` reads a BootMii `keys.bin`, a 16-byte file, or a text file with the key as 32 hex digits.
   `gbdisc` checks the SHA-1 hash of each cluster that it reads. With a wrong key, it stops at the first cluster.
2. wit. If you give no key file, the installer runs `wit extract` with wit 3.05a (Wiimms ISO Tools).

`gbdisc` reads ISO and one-file WBFS. wit also reads WIA, CISO and WDF.
The installer does not read RVZ. Use Dolphin to convert an RVZ file to ISO first.

## Downloads

`tools.lock` gives the URL, SHA-256 and size of each tool. If a file has a different SHA-256, the install does not use it.
The installer looks for each file in this order:

1. `packages\` in the kit. The release zip has all four files there, so the install needs no internet.
2. `downloads\` in the install folder, from an earlier install.
3. The URL in `tools.lock`. A download that has a different SHA-256 stops the install.

| Tool | Size | When |
|---|---|---|
| Python 3.12.10, embeddable package | 11 MB | always (Windows) |
| w64devkit 2.11.0 (GCC 16.2) | 69 MB | always (Windows) |
| wit 3.05a, Cygwin build | 15 MB | no key file |
| SDL 3.4.18, mingw package | 5 MB | Windows build |

The installer unpacks the tools into `downloads\` in the install folder. For the licences, see `LICENSES.md`.

## Windows

Start `gbinstall.exe`. Select the disc image and the install folder. The key file is optional. Click Install.
The log shows each step. Cancel stops all the programs that the installer started.
The default folder is `%LOCALAPPDATA%\Programs\GBWii`. At the end, the installer makes a desktop shortcut to `gbwii\gblaunch.exe`.

You need about 4 GB of free disk space. The extracted disc uses 2.9 GB.
The number of compile jobs is the number of CPUs, with a maximum of 8. There is one job for each 1.5 GB of free memory.

## Linux

```sh
python3 installer/install.py install --disc GAME.wbfs --dest ~/gbwii-install --key-file keys.bin
python3 installer/install.py install --disc GAME.wbfs --dest ~/gbwii-install --wit /path/to/wit
```

The installer uses `gcc` and `g++` from `PATH`. `--target windows` makes `gbwii.exe` with `x86_64-w64-mingw32-gcc`.
`--wrap "nice -n 19"` puts a prefix before each compiler command. `--jobs N` sets the number of compile jobs.

## Files

| File | Use |
|---|---|
| `install.py` | The steps above. It also has `fetch NAME --cache DIR` and `strip-orig DIR`. |
| `gbdisc.c`, `wiicrypt.c`, `wiicrypt.h` | The disc reader: WBFS, ISO, AES-128-CBC, SHA-1 and SHA-256. `gbdisc selftest` tests the crypto. |
| `gbinstall.c`, `gbinstall.rc`, `gbinstall.manifest`, `build_gbinstall.sh` | The installer window. It uses the theme of the launcher (`launcher/lskin.c`). `build_gbinstall.sh` runs on Linux or WSL. Put `gbinstall.exe` in the top folder of the kit. |
| `tools.lock` | The pinned tools. |
| `release.sh VERSION` | Makes `dist/gbtvg-stylized-VERSION.zip`: the committed files of HEAD, `gbinstall.exe` and `packages/`. It runs on Linux or WSL. |
