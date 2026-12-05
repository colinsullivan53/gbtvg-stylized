#!/bin/sh
# build_gbinstall.sh: cross-compiles gbinstall.exe (the installer window) with mingw-w64, static, system DLLs only
# SPDX-License-Identifier: GPL-3.0-or-later
set -e
D=$(cd "$(dirname "$0")" && pwd)
OUT=${OUT:-$D/build}
mkdir -p "$OUT"
# LOCK names a flock file when other builds share the machine.
run() { if [ -n "$LOCK" ]; then flock "$LOCK" nice -n 19 "$@"; else nice -n 19 "$@"; fi; }
run x86_64-w64-mingw32-gcc -O2 -Wall -Wextra -municode -mwindows -static -s -o "$OUT/gbinstall.exe" \
    "$D/gbinstall.c" "$D/wiicrypt.c" -lurlmon -lcomctl32 -lcomdlg32 -lshell32 -lole32 -luuid
run x86_64-w64-mingw32-gcc -O2 -Wall -Wextra -municode -static -s -o "$OUT/gbdisc.exe" "$D/gbdisc.c" "$D/wiicrypt.c"
echo "$OUT/gbinstall.exe"
